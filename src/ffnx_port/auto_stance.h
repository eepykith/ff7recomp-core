// auto_stance.h - what auto battle does with a turn, by its stance (battle_menu.cpp includes this
// inside its namespace and carries the choice out through the game's own menu).
//
//   Attack only  the first command: Attack, or the Limit when it is ready (which one: auto_limits.h)
//   Aggressive   what does the most now: Limit, else the best attack spell no enemy it is aimed at resists, when it takes
//                clearly more off them than an Attack (weaknesses and all it hits counted), else Attack
//   Balanced     revive, heal below half HP, cure statuses, then Limit or Attack
//   Defensive    revive, heal below 70 %, cure statuses, Barrier / MBarrier, Regen, then Limit or Attack; never two
//                turns of barriers in a row, so it still attacks, and none when the fight is as good as over
//   Auto         one of these four for each turn (auto_roles.h)
// An attack goes to the enemy nearest to falling that what the party has already chosen doesn't fell
// (auto_damage.h). When a member's Attack, Limit or a caster's spell is sure to end the fight, no cure is spent on a status.
//   A caster (casts_first: Aerith, or whoever is built as one), but not in Attack only: an attack spell
//                wherever another would Attack, while they can cast any; in Balanced and Defensive, and as Auto's healer, they
//                keep the MP for one heal
//   nobody in reach (a flying enemy, Bottomswell), or nobody a weapon hurts, in all four: an attack spell where the member would
//                Attack or use a Limit that can't reach either; without one that works, Defend
//
// Only what the character has is used: Magic and Enemy Skill, by what the game's attack data says a
// spell does (so a mod's spells count as what they became), and where no spell of theirs does it, items (auto_items.h),
// as the player's setting allows. With little MP an Ether, or attack spells (not a caster's) and barriers stop, so what is
// left is for healing. Summons and W-Magic are left to the player.
//
// The attack data as the battle uses it (1.02 US): 0xDB9690, 0x1C bytes an attack (0x437814 reads
// +4 and +0xC): +4 u16 MP cost, +0xC target flags (2 starts on the enemies, 4 several, 8 one / all),
// +0xE formula (low half: 2 magic, 4 share of max HP, 5 cure), +0xF power, +0x10 restores (0 HP,
// 1 MP, 2 a status), +0x11 status chance (0x40 cures it, 0x80 switches it, 0xFF none), +0x14 u32
// statuses, +0x18 u16 elements, +0x1A u16 special, inverted (1 MP instead of HP, 0x200 reflectable).
// A spell's entry in the battle record: +0 index, +1 cost, +2 uses left with All, +4 with Quadra
// Magic, +5 target flags, +6 bit 2: can't be cast. The game brings +5 and +6 up to date only when
// the list opens, a command's (+3 bit 2) when the commands do: 0x9A8B1E, 0x44 a member, has a bit
// for each that is out of date (1 commands, 2 Magic, 8 Enemy Skill; 0x437679).
#pragma once

enum { STANCE_ATTACK, STANCE_AGGRESSIVE, STANCE_BALANCED, STANCE_DEFENSIVE, STANCE_COUNT, STANCE_AUTO = STANCE_COUNT };

constexpr uint32_t k_attacks = 0xDB9690, k_selectable = 0x9A889A, k_stale = 0x9A8B1E, k_stale_stride = 0x44;
constexpr uint32_t k_scene_types = 0x9A8E9C;                      // the enemies' records, 0xB8 bytes a type
constexpr uint32_t k_actors = 0x9AB0DC, k_actor_stride = 0x68;    // +0x26 absorbs, +0x54 takes nothing of (elements)
constexpr uint32_t S_SILENCE = 1u << 7, S_FROG = 1u << 11, S_PETRIFY = 1u << 14, S_REGEN = 1u << 15,
                   S_BARRIERS = 3u << 16, S_REFLECT = 1u << 18, S_SHIELD = 1u << 20, S_BERSERK = 1u << 23, S_PEERLESS = 1u << 24,
                   S_RESIST = 1u << 29, S_IMPRISONED = 1u << 31;
constexpr uint32_t S_HELPLESS = 1u << 2 | 1u << 6 | 1u << 10 | S_PETRIFY | 1u << 25 | S_IMPRISONED;   // asleep, confused, stopped, ..., paralysed
// The statuses worth a turn to cure. Not Fury and Sadness (often wanted), nor Slow.
constexpr uint32_t S_SLEEP = 1u << 2, S_POISON = 1u << 3, S_CONFUSED = 1u << 6, S_STOP = 1u << 10, S_SLOWNUMB = 1u << 13,
                   S_PARALYSED = 1u << 25, S_BLIND = 1u << 26;
constexpr uint32_t S_CURED = S_SLEEP | S_POISON | S_CONFUSED | S_SILENCE | S_STOP | S_FROG | 1u << 12 | S_SLOWNUMB | S_PETRIFY | S_BERSERK |
                             S_PARALYSED | S_BLIND;
constexpr int k_white_wind = 0x4B;
constexpr int k_win_eskill = 4, k_win_item = 5, k_win_magic = 6;

// The stance the member in `slot` fights in: their own, or the party's.
int stance_of(int slot) {
    const unsigned who = ff7_externals.savemap ? (unsigned char)ff7_externals.savemap->party_members[slot] : 0xFF;
    return who < 9 && ff7_booster_stance_of[who] >= 0 ? ff7_booster_stance_of[who] : ff7_booster_stance;
}

struct Plan {
    enum Kind { NONE, HEAL, REVIVE, SUPPORT, OFFENSE, ETHER, CURE } kind = NONE;
    int window = 0, index = 0;     // the list and the entry in it
    int id = 0;                    // what must still be there: the spell's index, or the item's number
    int command = 0;               // the command that opens the list, as column * 4 + row
    int target = -1;               // the actor, also when `all` turns out not to be possible
    bool all = false;              // the whole side
    unsigned members = 0;          // the party members it reaches, a bit each
    int amount = 0;                // HP it is expected to give each of them
    uint32_t status = 0;           // statuses it gives them
    uint32_t cures = 0;            // the target's statuses it is for
    bool cancel = false;           // it can't be done any more: back to the commands
    int steps = 0;
    std::string why;               // in a word or two, for the panels; also of the plain command, with NONE
};
Plan plain(const char *why) { Plan p; p.why = why; return p; }

struct AttackData { unsigned cost, target, formula, power, restores, chance, elements, special; uint32_t status; };
AttackData attack_data(int i) {
    const uint32_t a = k_attacks + 0x1C * (uint32_t)i;
    const unsigned elements = rd<uint16_t>(a + 0x18);         // 0xFFFF: none (0x5C998C)
    return { rd<uint16_t>(a + 4), rd<uint8_t>(a + 0xC), rd<uint8_t>(a + 0xE), rd<uint8_t>(a + 0xF), rd<uint8_t>(a + 0x10),
             rd<uint8_t>(a + 0x11), elements == 0xFFFF ? 0 : elements, rd<uint16_t>(a + 0x1A), rd<uint32_t>(a + 0x14) };
}

Plan::Kind spell_kind(int attack, const AttackData &a) {
    const bool gives = a.chance != 0xFF && !(a.chance & 0xC0), cures = a.chance != 0xFF && (a.chance & 0xC0) == 0x40;
    const unsigned formula = a.formula & 0xF;
    if (a.target & 2) return formula == 2 && a.power && a.power != 0xFF && (a.special & 1) ? Plan::OFFENSE : Plan::NONE;
    if (cures && (a.status & 1)) return Plan::REVIVE;
    if ((a.elements & 0x200) && a.restores == 0 && (formula == 4 || formula == 5 || attack == k_white_wind)) return Plan::HEAL;
    if (cures && (a.status & S_CURED)) return Plan::CURE;
    if (gives && a.power == 0 && (a.status & (S_BARRIERS | S_REGEN))) return Plan::SUPPORT;
    return Plan::NONE;
}

// One spell a member has, as it can be aimed now.
struct Spell {
    Plan::Kind kind;
    int window, index, id, command, attack;
    AttackData data;
    unsigned cost;
    bool one, several;             // can be aimed at one; at a whole side
};

// Chosen and on its way: nobody does the same again. The caster's MP goes down when it happens.
struct Sent { Plan plan; long long until = 0; int mp = 0; bool cast = false, guarded = false, queued = false; int hp[3] = {}; } g_sent[3];
bool g_guarded[3];                 // this member's last turn went to barriers or Regen
// It was not chosen after all (the player took over, or the turn is still open).
void sent_undo(int slot) {
    if (g_sent[slot].plan.kind != Plan::NONE) g_guarded[slot] = g_sent[slot].guarded;
    g_sent[slot] = Sent{};
}

const auto &actor(int i) { return ff7_externals.battle_context->actor_vars[i]; }
bool in_party(int i) {
    return ff7_externals.savemap && (unsigned char)ff7_externals.savemap->party_members[i] != 0xFF && actor(i).maxHP > 0;
}

// Whom a whole side means for these actors: in a side attack the party stands in two groups, in a
// pincer attack the enemies do, and "all" is the group the hand starts in (0x6D883E, 0x6E5C52).
unsigned group_of(int first) {
    const uint8_t layout = rd<uint8_t>(k_layout);
    const bool split = first < 4 ? layout == 3 || (layout >= 5 && layout <= 7) : layout == 4;
    for (int g = 0; split && g < 3; g++) {
        const unsigned m = rd<uint16_t>(k_groups + 2 * g);
        if (m >> first & 1u) return m;
    }
    return 0x3FF;
}

// What was chosen has happened, or never will: the others go by what they see again.
void sent_update() {
    for (int s = 0; s < 3; s++) {
        Sent &o = g_sent[s];
        if (o.plan.kind == Plan::NONE) continue;
        const uint32_t bad = S_HELPLESS | S_BERSERK | (o.plan.window == k_win_item || !o.plan.window ? 0 : S_SILENCE | S_FROG);
        bool over = now_ms() > o.until || !in_party(s) || actor(s).currentHP <= 0 || (actor(s).statusMask & bad);
        if (!o.cast && (int)actor(s).currentMP < o.mp) {
            o.cast = true;
            o.until = std::min(o.until, now_ms() + k_land_ms);
        }
        if (!o.cast) o.mp = actor(s).currentMP;      // an Ether meanwhile: the next fall counts
        // A Limit has no MP to go by: until it starts, a rise in HP is something else's (Regen, a Potion).
        bool waits = false;
        if (!o.plan.window) {
            Action w[4];
            const int n = actions_waiting(s, w, 4);
            waits = std::any_of(w, w + n, [](const Action &a) { return a.command == 0x14; });
            if (o.queued && !waits) o.until = std::min(o.until, now_ms() + k_land_ms);
            o.queued = waits;
            waits = waits || (rd<int16_t>(k_state) >= 0 && rd<uint8_t>(k_slot) == s);
        }
        for (int i = 0; i < 3; i++) {
            const int hp = actor(i).currentHP;
            if (o.cast && !waits && (o.plan.members >> i & 1u) && hp > o.hp[i]) over = true;
            o.hp[i] = hp;
        }
        if (over) o = Sent{};
    }
}

#include "auto_items.h"

struct Ally;
int heal_amount(int slot, const Spell &s, const Ally &to);
bool bounces(const Spell &s, uint32_t status);
struct LimitGives { int hp = 0; bool revives = false; uint32_t cures = 0; };
LimitGives limit_gives(int slot, unsigned id, int max);   // auto_limits.h

// A member as they will be once what the others chose has happened: auto battle's spells and Limits, and
// anybody's items, spells and Limits, the player's too (an item leaves the line in the same moment it does its work).
struct Ally { bool there = false, up = false; int hp = 0, max = 0; uint32_t status = 0; };
Ally ally(int i, int self) {
    Ally a;
    if (!in_party(i)) return a;
    a.max = actor(i).maxHP; a.hp = actor(i).currentHP; a.status = actor(i).statusMask;
    // not one blown out of the battle (Midgar Zolom, Ruby Weapon): they keep their HP, but can't be chosen
    a.there = (rd<uint16_t>(k_selectable) >> i & 1u) && !(a.status & (S_PETRIFY | S_IMPRISONED));
    for (int s = 0; s < 3; s++) {
        const Sent &o = g_sent[s];
        if (s == self || o.plan.kind == Plan::NONE || !(o.plan.members >> i & 1u)) continue;
        if (o.plan.kind == Plan::REVIVE && a.hp <= 0) a.hp = a.max;      // healed on a later turn, once up
        if (a.hp > 0) a.hp = std::min(a.max, a.hp + o.plan.amount);
        a.status |= o.plan.status;
    }
    for (int s = 0; s < 3; s++) {
        if (s == self || !in_party(s) || actor(s).currentHP <= 0 || (actor(s).statusMask & (S_HELPLESS | S_BERSERK))) continue;
        Action w[4];
        const int n = actions_waiting(s, w, 4);
        for (int k = 0; k < n; k++) {
            if (!(w[k].targets >> i & 1u)) continue;
            if (!item_command(w[k].command)) {     // what the player chose; auto battle's own is in g_sent
                if (g_sent[s].plan.kind != Plan::NONE) continue;
                if (w[k].command == 0x14 && !(a.status & (S_SHIELD | S_PEERLESS))) {
                    const LimitGives l = limit_gives(s, w[k].attack, a.max);
                    if (l.revives && a.hp <= 0) a.hp = a.max;
                    else if (a.hp > 0) a.hp = std::min(a.max, a.hp + l.hp);
                }
                const int first = w[k].command == 2 || w[k].command == 0x15 ? 0 : w[k].command == 0x0D ? 0x48 : 128;
                if (first + w[k].attack >= 128) continue;
                Spell p{};
                p.attack = first + w[k].attack; p.data = attack_data(p.attack); p.kind = spell_kind(p.attack, p.data);
                if (p.data.cost > actor(s).currentMP || (actor(s).statusMask & (S_SILENCE | S_FROG)) || bounces(p, a.status)) continue;
                const unsigned side = w[k].targets & 7u;
                if (p.kind == Plan::REVIVE && a.hp <= 0) a.hp = a.max;
                else if (p.kind == Plan::HEAL && a.hp > 0) a.hp = std::min(a.max, a.hp + heal_amount(s, p, a) * ((side & (side - 1)) && p.attack != k_white_wind ? 2 : 3) / 3);
                else if (p.kind == Plan::SUPPORT) a.status |= p.data.status;
                continue;
            }
            const ItemDoes d = item_does(w[k].attack, s, i);
            if (d.revives && a.hp <= 0) a.hp = a.max;
            else if (a.hp > 0) a.hp = std::min(a.max, a.hp + d.hp);
        }
    }
    a.up = a.hp > 0;
    return a;
}

int find_command(int slot, unsigned id) {
    for (int i = 0; i < 16; i++) if (rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0x4C + 6 * i) == id) return i;
    return -1;
}
bool command_blocked(int slot, int i) { return rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0x4C + 6 * i + 3) & 2; }
bool stale(int slot, unsigned bit) { return rd<uint8_t>(k_stale + k_stale_stride * (uint32_t)slot) & bit; }

// Quadra Magic linked to a spell of the member's Magic list, with uses left.
bool has_quadra(int slot, int spell) {
    for (uint32_t i = 0; i < 56; i++) {
        const uint32_t e = k_rec + k_rec_stride * (uint32_t)slot + 0x108 + 8 * i;
        if (rd<uint8_t>(e) == spell) return rd<uint8_t>(e + 4);
    }
    return false;
}

// ---- reach ----
// As 0x5DA278 has it: what cuts, hits or punches (elements 0x400, 0x800, 0x1000), and Steal, doesn't get
// to an enemy whose row is 16 or more (a script can move it there), and with nobody left the turn is
// lost ("Can't reach!!"). Guns shoot (0x2000), and Long Range gets to everyone. Attack and the commands
// built on it have the weapon's elements and the member's own (0x5C9C64); a Limit only has its own.
constexpr uint32_t k_weapons = 0x9A8E54, k_weapon_stride = 0x18;   // +0xE: the elements
constexpr unsigned k_melee = 0x1C00;
constexpr uint32_t k_limits = k_rec + 0xB4;                        // the level's Limits, as the attack data
bool weapon_command(unsigned id) { return id == 1 || id == 9 || id == 0x0A || id == 0x11 || (id >= 0x18 && id <= 0x1B); }
unsigned weapon_elements(int slot) {
    return rd<uint16_t>(k_weapons + k_weapon_stride * (uint32_t)slot + 0xE) | rd<uint16_t>(k_rec + k_rec_stride * (uint32_t)slot + 0x3C);
}
unsigned limit_elements(int slot, int i) {
    const unsigned e = i < 3 ? rd<uint16_t>(k_limits + k_rec_stride * (uint32_t)slot + 0x1C * (uint32_t)i + 0x18) : 0;
    return e == 0xFFFF ? 0 : e;
}
// The enemies something with these elements doesn't get to, a bit an actor.
unsigned out_of_reach(int slot, unsigned elements) {
    if (!(elements & k_melee) || (rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0x23) & 4)) return 0;
    unsigned far = 0;
    for (int i = 4; i < 10; i++) if (rd<uint8_t>(k_actors + k_actor_stride * (uint32_t)i + 0x4E) >= 16) far |= 1u << i;
    return far;
}
unsigned enemies_up() {
    unsigned up = 0;
    for (int i = 4; i < 10; i++) if ((rd<uint16_t>(k_selectable) >> i & 1u) && actor(i).currentHP > 0) up |= 1u << i;
    return up;
}
// Somebody is there, but nobody it gets to.
bool reaches_nobody(int slot, unsigned elements) {
    const unsigned up = enemies_up();
    return up && !(up & ~out_of_reach(slot, elements));
}
// The member's first command, or 0xFF.
unsigned first_command(int slot) {
    unsigned id = 0xFF;
    for (uint32_t i = 0; i < 16 && id == 0xFF; i++) id = rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0x4C + 6 * i);
    return id;
}

bool limit_usable(int slot, int i);            // auto_limits.h
bool can_get(int e, uint32_t status);
bool nearly_won(int slot);                     // auto_roles.h
bool now_healer(int slot);
int stance_now(int slot);

#include "auto_damage.h"

// The member's first command would be a lost turn: it gets to nobody, or does nothing to those it gets to.
bool first_is_lost(int slot, unsigned id) {
    if (id == 0x14) {
        for (int i = 0; i < 3; i++) {
            const uint8_t l = rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0xAC + i);
            if (l == 0x7F || l == 0xFF) break;
            if (limit_usable(slot, i)) return false;
        }
        return enemies_up();
    }
    const unsigned up = enemies_up();
    unsigned hurt = up & ~out_of_reach(slot, weapon_elements(slot)) & ~unhurt_by_weapon(slot);
    if (id == 0x1A) for (int e = 4; e < 10; e++) if ((hurt >> e & 1u) && !can_get(e, 1)) hurt &= ~(1u << e);   // Flash is Death, no damage (0x5CA651)
    return weapon_command(id) && up && !hurt;
}

// f(spell) for each Magic and Enemy Skill the member has that a stance can use, cost and seals aside
template <class F> void each_spell(int slot, F f) {
    struct { unsigned command; int window; uint32_t base; int n, first; } const lists[2] = {
        { 2, k_win_magic, 0x108, 56, 0 }, { 0x0D, k_win_eskill, 0x348, 24, 0x48 } };
    for (const auto &l : lists) {
        const int command = find_command(slot, l.command);
        if (command < 0) continue;
        for (int i = 0; i < l.n; i++) {
            const uint32_t e = k_rec + k_rec_stride * (uint32_t)slot + l.base + 8 * i;
            const int id = rd<uint8_t>(e);
            if (id == 0xFF || l.first + id >= 128) continue;
            Spell s;
            s.window = l.window; s.index = i; s.id = id; s.command = command; s.attack = l.first + id;
            s.data = attack_data(s.attack);
            s.kind = spell_kind(s.attack, s.data);
            if (s.kind == Plan::NONE) continue;
            s.cost = rd<uint8_t>(e + 1);
            unsigned t = s.data.target;
            if (l.window == k_win_magic) {                    // as 0x437814 does when the list opens
                if ((t & 8) && !rd<uint8_t>(e + 2) && !rd<uint8_t>(e + 4)) t &= ~0xCu;
                if (rd<uint8_t>(e + 4)) t = (t & ~8u) | 4;
            }
            s.several = t & 4; s.one = !(t & 4) || (t & 8);
            f(s);
        }
    }
}

// For the time being, the MP there will be after an Ether (0: what there is).
int g_after_ether = 0;
// Blocked, although a spell of this command could be paid for.
bool sealed(int slot, int command) {
    bool paid = false;
    if (command_blocked(slot, command)) each_spell(slot, [&](const Spell &s) { paid |= s.command == command && (int)s.cost <= (int)actor(slot).currentMP; });
    return paid;
}
bool can_cast(int slot, const Spell &s) {
    return !(actor(slot).statusMask & (S_SILENCE | S_FROG)) && (int)s.cost <= (g_after_ether ? g_after_ether : (int)actor(slot).currentMP) &&
           !(g_after_ether ? sealed(slot, s.command) : command_blocked(slot, s.command));
}
// under a quarter; of 999 at most, HP<->MP makes it 9999
bool low_mp(int slot) { return (int)actor(slot).currentMP * 4 < std::min<int>(actor(slot).maxMP, 999); }

// The MP there is when these Ethers are no longer drunk, or none is left to spare. full: drunk while they are of use.
int mp_after(int slot, const Plan &ether, bool full = false) {
    int mp = actor(slot).currentMP, spare = stock_of(ether.id).count - ff7_booster_items_keep;
    const int most = actor(slot).maxMP, gives = item_does((unsigned)ether.id, slot, slot).mp;
    while (gives > 0 && spare-- > 0 && mp < most && (full || mp * 4 < std::min(most, 999))) mp += gives;
    return std::min(mp, most);
}

Plan to_plan(const Spell &s, int target, bool all) {
    Plan p;
    p.kind = s.kind; p.window = s.window; p.index = s.index; p.id = s.id; p.command = s.command; p.target = target; p.all = all;
    return p;
}

// The candidate that does the most; one that does nearly as much (`enough` of it) for less MP is better.
struct Best {
    struct Option { Plan plan; double worth; unsigned cost; };
    std::vector<Option> options;
    void add(const Plan &p, double worth, unsigned cost) { if (worth > 0) options.push_back({ p, worth, cost }); }
    Plan pick(double *worth = nullptr, double enough = 0.9) const {
        double most = 0;
        for (const Option &o : options) most = std::max(most, o.worth);
        const Option *b = nullptr;
        for (const Option &o : options)
            if (o.worth >= most * enough && (!b || o.cost < b->cost || (o.cost == b->cost && o.worth > b->worth))) b = &o;
        if (worth) *worth = b ? b->worth : 0;
        return b ? b->plan : Plan{};
    }
};

int heal_amount(int slot, const Spell &s, const Ally &to) {
    const auto &c = actor(slot);
    if (s.attack == k_white_wind) return c.currentHP;
    if ((s.data.formula & 0xF) == 4) return (int)((long long)to.max * s.data.power / 32);
    return 22 * (int)s.data.power + 6 * ((int)c.level + (int)c.magAtk);
}
bool bounces(const Spell &s, uint32_t status) { return !(s.data.special & 0x200) && (status & S_REFLECT); }

std::string pct_text(const Ally &a) { return std::to_string(std::max(1LL, (long long)a.hp * 100 / a.max)) + "% HP"; }

bool turn_ends_it(int slot, int stance = STANCE_BALANCED);   // below, after strike

// The item that revives one of them (pct 0), or the smallest that does for the worst hurt of those under pct % of
// their HP that one can help.
Plan item_care(int slot, const Ally (&a)[3], int pct) {
    for (unsigned tried = 0;;) {
        int who = -1;
        for (int i = 0; i < 3; i++) {
            if (tried >> i & 1u || !a[i].there || a[i].up != (pct > 0)) continue;
            if (pct && (long long)a[i].hp * 100 >= (long long)a[i].max * pct) continue;
            if (who < 0 || (long long)a[i].hp * a[who].max < (long long)a[who].hp * a[i].max) who = i;
        }
        if (who < 0) return Plan{};
        tried |= 1u << who;
        const Ally &to = a[who];
        Best best;
        each_item(slot, [&](int id, int index) {
            const ItemDoes d = item_does((unsigned)id, slot, who);
            if (d.full || d.all) return;
            Plan p = item_plan(slot, pct ? Plan::HEAL : Plan::REVIVE, id, index, who);
            if (!pct) { p.why = "fallen"; best.add(p, d.revives, 0); return; }
            // enough to matter, as with a spell
            if (d.hp <= 0 || !((long long)d.hp * 10 >= to.max || (long long)(to.hp + d.hp) * 100 >= (long long)to.max * pct || (long long)d.hp * 2 >= to.hp)) return;
            p.amount = d.hp; p.why = pct_text(to);
            best.add(p, std::min(d.hp, to.max - to.hp), (unsigned)d.hp);
        });
        const Plan p = best.pick();
        if (p.kind != Plan::NONE) return p;
    }
}

// Revive, else heal those under pct % of their HP: with a spell, or else an item (those under half). dry: only MP is
// missing, and an Ether can help. last: only an item would heal them, and their usual turn ends the fight instead.
Plan plan_care(int slot, int pct, bool *dry, bool *last = nullptr) {
    Ally a[3];
    int fallen = -1;
    bool hurt = false, unpaid = false;
    const unsigned near = group_of(slot);
    for (int i = 0; i < 3; i++) {
        a[i] = ally(i, slot);
        if (!a[i].there) continue;
        if (a[i].up && (a[i].status & (S_SHIELD | S_PEERLESS))) a[i].there = false;     // no cure works on them
        else if (!a[i].up) { if (fallen < 0) fallen = i; }
        else if ((long long)a[i].hp * 100 < (long long)a[i].max * pct) hurt = true;
    }
    Best revive, heal;
    each_spell(slot, [&](const Spell &s) {
        const bool useful = (s.kind == Plan::REVIVE && fallen >= 0) || (s.kind == Plan::HEAL && hurt);
        if (!useful) return;
        const bool paid = can_cast(slot, s);
        if (!paid && !(s.cost > actor(slot).currentMP && s.cost <= actor(slot).maxMP)) return;
        const auto add = [&](Best &to, const Plan &p, double worth) {
            if (paid) to.add(p, worth, s.cost);
            else if (worth > 0) unpaid = true;
        };
        if (s.kind == Plan::REVIVE) {
            bool all = !s.one;                 // with Quadra Magic only the side can be aimed at
            for (int i = 0; i < 3 && all; i++) if (a[i].there && (near >> i & 1u) && bounces(s, a[i].status)) return;
            int who = fallen;
            if (all) {                         // so one who is there, not the first of them all
                who = -1;
                for (int i = 0; i < 3 && who < 0; i++) if (a[i].there && !a[i].up && (near >> i & 1u)) who = i;
                if (who < 0) return;
            }
            Plan p = to_plan(s, who, all);
            p.members = 1u << who; p.why = "fallen";
            add(revive, p, 1);
            return;
        }
        // enough to matter: a tenth of their HP, half of what they have left, or over the line; White Wind
        // gives what its caster has left, so from someone nearly down the second says nothing
        const auto helps = [&](int i, int amount) {
            return (long long)amount * 10 >= a[i].max || (long long)(a[i].hp + amount) * 100 >= (long long)a[i].max * pct ||
                   (s.attack != k_white_wind && (long long)amount * 2 >= a[i].hp);
        };
        int worst = -1;
        double total = 0;
        unsigned reach = 0;
        int least = 0x7FFFFFFF;
        bool needed = false, bad = false;      // for the side: one of them is that hurt; one would send it to the enemy
        for (int i = 0; i < 3; i++) {
            if (!a[i].there || !a[i].up) continue;
            const bool there = near >> i & 1u, low = (long long)a[i].hp * 100 < (long long)a[i].max * pct;
            if (bounces(s, a[i].status)) { bad |= there; continue; }
            if (there) {
                reach |= 1u << i;
                const int each = heal_amount(slot, s, a[i]) * (s.attack == k_white_wind ? 3 : 2) / 3;   // shared out, it is weaker
                least = std::min(least, each);
                total += std::min(each, a[i].max - a[i].hp);
                needed |= low && helps(i, each);
            }
            if (low && (worst < 0 || (long long)a[i].hp * a[worst].max < (long long)a[worst].hp * a[i].max)) worst = i;
        }
        if (worst < 0) return;
        if (s.one) {
            Plan p = to_plan(s, worst, false);
            p.members = 1u << worst; p.amount = heal_amount(slot, s, a[worst]);
            p.why = pct_text(a[worst]);
            if (helps(worst, p.amount)) add(heal, p, std::min(p.amount, a[worst].max - a[worst].hp));
        }
        if (s.several && needed && !bad) {     // All has few uses: only when it does clearly more
            Plan p = to_plan(s, worst, true);
            p.members = reach; p.amount = least; p.why = "party hurt";
            add(heal, p, s.one ? total * 0.8 : total);
        }
    });
    Plan p = revive.pick();
    if (p.kind == Plan::NONE && fallen >= 0) p = item_care(slot, a, 0);
    if (p.kind == Plan::NONE) p = heal.pick();
    if (p.kind == Plan::HEAL) {                // the worst hurt nearly down, and not reached (Reflect, a side attack)
        int who = -1;
        for (int i = 0; i < 3; i++)
            if (a[i].there && a[i].up && (who < 0 || (long long)a[i].hp * a[who].max < (long long)a[who].hp * a[i].max)) who = i;
        if (who >= 0 && !(p.members >> who & 1u) && (long long)a[who].hp * 10 < (long long)a[who].max * 3) {
            Best other;
            for (const Best::Option &o : heal.options) if (o.plan.members >> who & 1u) other.options.push_back(o);
            Plan q = other.pick();
            if (q.kind == Plan::NONE) q = item_care(slot, a, 30);
            if (q.members >> who & 1u) p = q;
        }
    } else if (p.kind == Plan::NONE && hurt) {
        p = item_care(slot, a, std::min(pct, 50));
        if (p.kind != Plan::NONE && turn_ends_it(slot)) {
            if (last) *last = true;
            *dry = false;
            return Plan{};
        }
    }
    *dry = p.kind == Plan::NONE && unpaid;
    return p;
}

// Is this member better at magic than with a weapon? By Magic against Strength with armour, accessory, Materia
// and Sources counted, but not what the weapon adds (0x6C51FC sums them up; the last weapons add a lot of Magic
// to anyone's). Aerith has 1.3 to 1.45 at any level and nobody else over 1.25 of their own, so the others get
// there by how they are equipped. And not with nothing but a spell a weapon does twice as much as.
bool casts_first(int slot) {
    if (!in_party(slot)) return false;
    const uint32_t rec = k_rec + k_rec_stride * (uint32_t)slot;
    int str = rd<uint8_t>(rec + 2), mag = rd<uint8_t>(rec + 4);
    for (uint32_t k = 0; k < 4; k++) {         // the weapon's: which stat, how much
        const int id = rd<uint8_t>(rec + 0x41C + k), n = rd<uint8_t>(rec + 0x420 + k);
        if (id == 0) str -= n;
        if (id == 2) mag -= n;
    }
    if (mag <= 0 || mag * 4 < std::max(1, str) * 5) return false;
    const auto &c = actor(slot);
    const int level = c.level, a = rd<uint8_t>(at(slot, 0xD)), attack = a + (a + level) / 32 * (a * level / 32);
    bool good = false;
    each_spell(slot, [&](const Spell &s) {
        good |= s.kind == Plan::OFFENSE && (int)s.cost <= (int)c.maxMP && 6 * ((int)c.magAtk + level) * (int)s.data.power / 16 * 2 >= attack;
    });
    return good;
}

// ---- cures ----
// The statuses of a party member a cure can take away (0x5DACB9): not what their equipment keeps on them
// or the battle has them immune to, and none through Resist or Peerless (0x434568).
uint32_t curable(int i) {
    const uint32_t s = actor(i).statusMask, r = k_actor2 + k_actor2_stride * (uint32_t)i;
    if (!in_party(i) || actor(i).currentHP <= 0 || !(rd<uint16_t>(k_selectable) >> i & 1u) || (s & (S_RESIST | S_PEERLESS | S_IMPRISONED))) return 0;
    uint32_t immune = rd<uint32_t>(r + 0x34);
    if (rd<uint8_t>(r + 0x29) & 8) immune |= S_BERSERK | S_FROG | S_CONFUSED;
    return s & S_CURED & ~immune;
}
// ... less what a waiting cure, the player's or another's, will take away.
uint32_t still_ill(int i, int self) {
    uint32_t s = curable(i);
    for (int m = 0; m < 3 && s; m++) {
        if (m == self || !in_party(m) || actor(m).currentHP <= 0 || (actor(m).statusMask & (S_HELPLESS | S_BERSERK))) continue;
        Action w[4];
        const int n = actions_waiting(m, w, 4);
        for (int k = 0; k < n; k++) {
            if (!(w[k].targets >> i & 1u)) continue;
            if (item_command(w[k].command)) { s &= ~item_cures(w[k].attack); continue; }
            if (w[k].command == 0x14) { s &= ~limit_gives(m, w[k].attack, 1).cures; continue; }
            const int first = w[k].command == 2 || w[k].command == 0x15 ? 0 : w[k].command == 0x0D ? 0x48 : 128;
            if (first + w[k].attack >= 128) continue;
            const AttackData a = attack_data(first + w[k].attack);
            if (a.cost > actor(m).currentMP || (actor(m).statusMask & (S_SILENCE | S_FROG)) || (!(a.special & 0x200) && (actor(i).statusMask & S_REFLECT))) continue;
            if (a.chance != 0xFF && (a.chance & 0xC0) == 0x40) s &= ~a.status;
        }
    }
    return s;
}
// Does a member have magic that a silence, or a fit of rage, keeps from the party?
bool wants_magic(int slot) {
    if (stance_of(slot) == STANCE_ATTACK) return false;
    bool any = false;
    each_spell(slot, [&](const Spell &) { any = true; });
    return any;
}
constexpr double k_stone = 1000, k_grave = 90, k_disabled = 60;     // out of it; soon out; asleep, or worse
// How much these statuses of a member matter.
double illness(int i, uint32_t s) {
    double n = 0;
    if (s & S_PETRIFY) return k_stone;
    if (s & S_SLOWNUMB) n += 90;
    if (s & S_CONFUSED) n += 80;
    if (s & S_PARALYSED) n += 75;
    if (s & S_STOP) n += 70;
    if (s & S_SLEEP) n += 60;
    if ((s & S_BERSERK) && wants_magic(i)) n += 50;
    if ((s & S_SILENCE) && wants_magic(i)) n += 45;
    if (s & S_FROG) n += 40;
    if (s & 1u << 12) n += 35;                 // Small
    if (s & S_POISON) n += 20;
    if ((s & S_BLIND) && (stance_of(i) == STANCE_ATTACK || !casts_first(i))) n += 15;
    return n;
}
// The gravest of these, by name.
const char *ill_name(uint32_t s) {
    static constexpr struct { uint32_t bit; const char *name; } names[] = {
        { S_PETRIFY, "petrified" }, { S_SLOWNUMB, "Slow-numb" }, { S_CONFUSED, "confused" }, { S_PARALYSED, "paralysed" }, { S_STOP, "stopped" },
        { S_SLEEP, "asleep" }, { S_BERSERK, "Berserk" }, { S_SILENCE, "silenced" }, { S_FROG, "a frog" }, { S_SMALL, "Small" },
        { S_POISON, "poisoned" }, { S_BLIND, "in Darkness" } };
    for (const auto &n : names) if (s & n.bit) return n.name;
    return "";
}

// The cure that helps the most, for `least` or more of illness(); with no spell for it an item, from `least_item` on,
// also when the spell is for something light and somebody can't act, or soon won't.
Plan plan_cure(int slot, double least, bool *dry, double least_item = 15) {
    uint32_t ill[3];
    bool any = false, unpaid = false, strips = false;
    for (int i = 0; i < 3; i++) {
        ill[i] = still_ill(i, slot);
        any |= ill[i] != 0;
        if (in_party(i)) strips |= (actor(i).statusMask & (S_RESIST | 1u << 28 | S_SHIELD)) != 0;
    }
    if (!any) return Plan{};
    const unsigned near = group_of(slot);
    Best best;
    each_spell(slot, [&](const Spell &s) {
        const bool wind = s.attack == k_white_wind;       // takes Resist and Death Force away, too, and Shield stops it
        if (s.kind != Plan::CURE && !(wind && s.data.chance != 0xFF && !strips)) return;
        double total = 0, top = 0, top_near = 0;
        int who = -1, who_near = -1, n = 0;    // the worst; of those a whole side reaches
        unsigned reach = 0;
        bool bad = false;
        for (int i = 0; i < 3; i++) {
            if (!in_party(i) || actor(i).currentHP <= 0) continue;
            const bool there = near >> i & 1u, back = bounces(s, actor(i).statusMask);
            if (there) { bad |= back; reach |= 1u << i; }
            const double w = back ? 0 : illness(i, ill[i] & s.data.status);
            if (there && w > 0) { total += w; n++; }
            if (there && w > top_near) { top_near = w; who_near = i; }
            if (w > top) { top = w; who = i; }
        }
        if (who < 0 || top < least) return;
        if (!can_cast(slot, s)) {
            unpaid |= s.cost > actor(slot).currentMP && s.cost <= actor(slot).maxMP && !(actor(slot).statusMask & (S_SILENCE | S_FROG));
            return;
        }
        const auto cure = [&](int i) {
            Plan p = to_plan(s, i, false);
            p.kind = Plan::CURE; p.cures = ill[i] & s.data.status; p.why = ill_name(p.cures);
            return p;
        };
        if (s.one) { Plan p = cure(who); p.members = 1u << who; best.add(p, top, s.cost); }
        if (s.several && !bad && (n > 1 || !s.one) && who_near >= 0 && top_near >= least) { Plan p = cure(who_near); p.all = true; p.members = reach; best.add(p, total, s.cost); }
    });
    Plan p = best.pick();
    const bool light = p.kind != Plan::NONE;
    if (!light || illness(p.target, p.cures) < k_disabled) {
        if (light) least_item = k_disabled;
        Best items;
        each_item(slot, [&](int id, int index) {
            const uint32_t cures = item_cures((unsigned)id);
            const int many = __builtin_popcount(cures);
            for (int i = 0; i < 3 && cures; i++) {
                const uint32_t c = ill[i] & cures;
                const double w = illness(i, c);
                if (!c || w < least_item || (many > 2 && w < 40)) continue;   // no Remedy for a Poison
                Plan q = item_plan(slot, Plan::CURE, id, index, i);
                q.cures = c; q.why = ill_name(c);
                items.add(q, w, (unsigned)many);
            }
        });
        const Plan q = items.pick();
        if (q.kind != Plan::NONE) p = q;
    }
    if (dry && p.kind == Plan::NONE && unpaid) *dry = true;
    return p;
}

#include "auto_limits.h"

// The statuses of `want` the party lacks, from the spell that gives the most of them.
Plan plan_support(int slot, uint32_t want) {
    Best best;
    const unsigned near = group_of(slot);
    each_spell(slot, [&](const Spell &s) {
        const uint32_t gives = s.data.status & want;
        if (s.kind != Plan::SUPPORT || !gives || !can_cast(slot, s)) return;
        int total = 0, top = 0, who = -1;
        unsigned reach = 0;
        bool bad = false;
        for (int i = 0; i < 3; i++) {
            const Ally a = ally(i, slot);
            if (!a.there || !a.up) continue;
            const bool there = near >> i & 1u;
            if (bounces(s, a.status)) { bad |= there; continue; }
            // Resist and Peerless keep good statuses away too
            const uint32_t lacks = a.status & (S_RESIST | S_PEERLESS) ? 0 : gives & ~a.status;
            const int n = (lacks >> 15 & 1) + (lacks >> 16 & 1) + (lacks >> 17 & 1);
            if (there) { reach |= 1u << i; total += n; }
            if (n > top) { top = n; who = i; }
        }
        if (who < 0) return;
        Plan p = to_plan(s, who, false);
        p.status = s.data.status;
        if (s.one) { p.members = 1u << who; best.add(p, top, s.cost); }
        if (s.several && !bad) { p.all = true; p.members = reach; best.add(p, total, s.cost); }
    });
    Plan p = best.pick();
    if (boss_fight()) p.why = "boss";
    return p;
}

// How much of a spell's damage an enemy takes: 2 weak, 1, 0.5 half, 0 none, -1 absorbs it (or reflects it)
double enemy_takes(int slot, const Spell &s, int enemy) {
    if (out_of_reach(slot, s.data.elements) >> enemy & 1u) return 0;
    if (bounces(s, actor(enemy).statusMask)) return -1;
    return takes_elements(s.data.elements, enemy);
}

bool leaves(int slot, const Spell &s, int keep) { return (int)s.cost + keep <= (g_after_ether ? g_after_ether : (int)actor(slot).currentMP); }
// The MP a caster doesn't spend on attack spells in Balanced and Defensive, nor as the one who heals on Auto: the cost of
// the spell they would heal somebody at half HP with; of a reviving one when they have no other. 0: none they can pay for.
int heal_reserve(int slot, int stance) {
    if (stance <= STANCE_AGGRESSIVE && !(stance_of(slot) == STANCE_AUTO && now_healer(slot))) return 0;
    Ally to;
    for (int i = 0; i < 3; i++) if (in_party(i)) to.max = std::max<int>(to.max, actor(i).maxHP);
    to.hp = to.max / 2;
    Best heal, revive;
    each_spell(slot, [&](const Spell &s) {
        if (!can_cast(slot, s)) return;
        Plan p = to_plan(s, slot, false);
        p.amount = (int)s.cost;
        if (s.kind == Plan::HEAL) heal.add(p, std::min(heal_amount(slot, s, to), to.max - to.hp), s.cost);
        if (s.kind == Plan::REVIVE) revive.add(p, 1, s.cost);
    });
    const Plan p = heal.pick();
    return p.kind != Plan::NONE ? p.amount : revive.pick().amount;
}

// The spell that takes the most HP off the enemies, an enemy's own HP at most and none off one that what
// waits already fells; so a nearly fallen one gets a cheap spell. least: how much of its damage an enemy
// must take for a spell to be worth a turn. worth: that HP. over: only one that takes more than this off them.
// keep: the MP that must be left.
Plan plan_offense(int slot, double least = 1, double *worth = nullptr, double over = 0, int keep = 0) {
    const Enemies f = enemies_after(slot);
    Best best;
    each_spell(slot, [&](const Spell &s) {
        if (s.kind != Plan::OFFENSE || !can_cast(slot, s) || (keep && !leaves(slot, s, keep))) return;
        const bool quadra = s.window == k_win_magic && has_quadra(slot, s.id);
        const auto off = [&](int e, bool shared) {
            const Damage d = magic_damage(slot, s.attack, e, shared, quadra);
            const int hp = f.standing >> e & 1u ? std::min(d.hp * (quadra ? 4 : 1), f.left[e]) : 0;
            return hp > 0 ? std::max(1, (int)(hp * d.chance)) : 0;
        };
        unsigned near = 0;                     // those "all" reaches
        for (int i = 4; i < 10 && !near; i++) if (f.up >> i & 1u) near = group_of(i) & f.up;
        int who = -1, most = 0, first = -1;
        double total = 0;
        int all = 0, n = 0;                    // the HP they have left, and how many they are
        double casts = 0;                      // one cast of Quadra Magic's at each
        bool bad = false;
        for (int i = 4; i < 10; i++) {
            if (!(f.up >> i & 1u)) continue;
            const double t = enemy_takes(slot, s, i);
            if (near >> i & 1u) {
                bad |= t < least;
                if (first < 0) first = i;
                total += off(i, near & (near - 1));
                if (f.standing >> i & 1u) {
                    all += f.left[i];
                    if (quadra) { const Damage d = magic_damage(slot, s.attack, i, true, true); casts += d.chance * std::min(d.hp, f.left[i]); }
                }
                n++;
            }
            const int hp = t < least ? 0 : off(i, false);
            if (hp > most || (hp && hp == most && f.left[i] < f.left[who])) { most = hp; who = i; }
        }
        if (quadra && n && (s.data.target & 0xC) != 4) total = std::min(4 * casts / n, (double)all);   // four casts, each at any one of them (0x5D9D66)
        if (s.one && who >= 0 && most > over) best.add(to_plan(s, who, false), most, s.cost);
        if (s.several && !bad && first >= 0 && total > over) best.add(to_plan(s, first, true), total, s.cost);
    });
    // in an ordinary fight a cheaper one is good enough sooner
    Plan p = best.pick(worth, boss_fight() ? 0.9 : 0.75);
    if (p.kind != Plan::NONE && !p.all && takes_elements(attack_data((p.window == k_win_eskill ? 0x48 : 0) + p.id).elements, p.target) == 2) p.why = "weak to it";
    return p;
}

// What the member does when nobody needs help: a ready Limit, an attack spell or (NONE) the first command. ends: one
// enemy is left, and this is sure to fell it.
Plan strike(int slot, int stance, unsigned first, bool *ends = nullptr) {
    const bool lost = first_is_lost(slot, first), ready = first == 0x14 && !lost, caster = lost || casts_first(slot), low = low_mp(slot);
    const Enemies f = enemies_after(slot);
    int last = -1, up = 0;
    if (f.standing && !(f.standing & (f.standing - 1))) for (int e = 4; e < 10; e++) if (f.standing >> e & 1u) last = e;
    for (int e = 4; e < 10; e++) up += f.up >> e & 1u;
    const auto fells = [&](double hp) { return last >= 0 && hp >= f.left[last]; };
    const auto done = [&](Plan p, bool fell) { if (ends) *ends = fell; return p; };
    double worth = 0;
    Plan p;
    const auto cast = [&](int keep) {
        p = plan_offense(slot, 1, &worth, caster || ready ? 0 : to_beat(slot), keep);      // no MP for what an Attack does as well
        if (p.kind == Plan::NONE && caster) p = plan_offense(slot, 0.5, &worth, 0, keep);
    };
    // a caster who heals keeps the MP for it, unless this spell ends the fight: a cheaper one or none; or the same one
    // after all, when nothing but magic is any use
    const auto save_mp = [&] {
        const int keep = caster && !lost && p.kind != Plan::NONE && !fells(worth) ? heal_reserve(slot, stance) : 0;
        if (!keep) return;
        const Plan was = p;
        const double did = worth;
        cast(keep);
        if (p.kind == Plan::NONE && (ready ? limit_pick(slot).kind == LimitPick::LOSES : hardly_hits(slot, did))) { p = was; worth = did; }
    };
    if (ready) {
        // low on MP nothing is cast to save one, unless it would do nothing and this is a caster
        const LimitPick limit = limit_pick(slot);
        const bool sure = limit.kind == LimitPick::DAMAGE && !reels(slot) && last >= 0 && fells(limit_does(slot, limit_at(slot, limit.i), last, f.left[last], up));
        if (low && !(limit.kind == LimitPick::WASTED && caster)) return done(Plan{}, sure);
        // Balanced and Defensive keep their MP for healing: one that does damage is used
        if (stance > STANCE_AGGRESSIVE && limit.kind == LimitPick::DAMAGE) return done(Plan{}, sure);
        cast(0);
        const bool spell = p.kind != Plan::NONE;
        // nor is one kept that ends the fight, for a spell that doesn't
        if (!limit_waits(slot, limit, spell ? worth : 0) || (sure && !fells(worth))) return done(Plan{}, sure);
        // nor for the MP of a heal: then a cheaper spell, or the Limit after all
        save_mp();
        if (p.kind == Plan::NONE) return done(Plan{}, sure);
        p.why = "saves Limit";
        return done(p, fells(worth));
    }
    // Auto has weighed what little MP is spent on
    if (caster || (stance == STANCE_AGGRESSIVE && (!low || stance_of(slot) == STANCE_AUTO))) {
        cast(0);
        if (p.kind != Plan::NONE) { save_mp(); if (p.kind == Plan::NONE) p = plain("keeps MP to heal"); }
    }
    if (lost && first != 0x14) p.why = reaches_nobody(slot, weapon_elements(slot)) ? "can't reach" : first == 0x1A ? "immune to Flash" : "immune to Attack";
    return done(p, p.kind != Plan::NONE ? fells(worth) : last >= 0 && first == 1 && weapon_fells(slot) > 0);
}
bool turn_ends_it(int slot, int stance) {
    const unsigned first = first_command(slot);
    // one that takes the member out of the player's hands never does (and limit_waits asks for the healer, who may ask this)
    if (first == 0x14 && !first_is_lost(slot, first) && limit_pick(slot).kind == LimitPick::LOSES) return false;
    bool ends = false;
    strike(slot, stance, first, &ends);
    return ends;
}

// Ether on oneself. Not when one sure Attack ends the fight, nor when no spell the stance uses would come of it: none known, silenced, or
// Magic sealed (blocked although a spell could be paid for).
Plan plan_ether(int slot, int stance, bool caster) {
    if ((actor(slot).statusMask & (S_SILENCE | S_FROG)) || turn_ends_it(slot, stance)) return Plan{};
    Best best;                                 // the smallest that fills what is missing
    each_item(slot, [&](int id, int index) {
        const ItemDoes d = item_does((unsigned)id, slot, slot);
        if (d.full || d.all || d.mp <= 0) return;
        Plan p = item_plan(slot, Plan::ETHER, id, index, slot);
        p.members = 0; p.why = "low MP";
        best.add(p, std::min<int>(d.mp, actor(slot).maxMP - actor(slot).currentMP), (unsigned)d.mp);
    });
    const Plan ether = best.pick();
    if (ether.kind == Plan::NONE) return ether;
    // to heal they are drunk until it can be paid, to attack only while MP is low
    bool useful = false;
    if (stance == STANCE_AGGRESSIVE || caster) {
        g_after_ether = mp_after(slot, ether);
        useful = plan_offense(slot, caster ? 0.5 : 1, nullptr, caster ? 0 : to_beat(slot)).kind != Plan::NONE;
        g_after_ether = 0;
    }
    const int most = mp_after(slot, ether, true);
    if (stance != STANCE_AGGRESSIVE) each_spell(slot, [&](const Spell &s) {
        const bool wanted = s.kind == Plan::HEAL || s.kind == Plan::REVIVE || s.kind == Plan::CURE || (stance == STANCE_DEFENSIVE && s.kind == Plan::SUPPORT);
        useful |= wanted && (int)s.cost <= most && !sealed(slot, s.command);
    });
    return useful ? ether : Plan{};
}

// The turn of the member in `slot`, whose first command is `first`; NONE: that command, as Attack only does
// (or Defend, when it is a lost turn).
Plan plan_turn(int slot, int stance, unsigned first) {
    if (stance < STANCE_ATTACK || stance >= STANCE_COUNT || !ff7_externals.battle_context || !in_party(slot)) return Plan{};
    const bool lost = first_is_lost(slot, first), ready = first == 0x14 && !lost;
    // the player's Attack only; Auto's still thinks about a ready Limit
    if (stance == STANCE_ATTACK && !lost && !(ready && stance_of(slot) == STANCE_AUTO)) return Plan{};
    const SpellsOnly only(stance == STANCE_DEFENSIVE && stance_of(slot) == STANCE_AUTO && g_support_turn[slot]);
    const bool caster = lost || casts_first(slot);      // magic is what there is
    const bool low = low_mp(slot);
    const LimitPick limit = ready ? limit_pick(slot) : LimitPick{};
    Plan p;
    bool dry = false;
    if (stance > STANCE_AGGRESSIVE) {
        // when this turn ends the fight anyway, statuses end with it, and only one of stone is cured (no EXP for them)
        const bool ends = turn_ends_it(slot, stance);
        // nearly alone, with somebody turned or turning to stone: that first
        int able = 0;
        for (int i = 0; i < 3; i++) able += in_party(i) && actor(i).currentHP > 0 && !(actor(i).statusMask & (S_HELPLESS | S_SLOWNUMB));
        if (able < 2 && (p = plan_cure(slot, ends ? k_stone : k_grave, &dry, ends ? k_stone : k_grave)).kind != Plan::NONE) return p;
        bool last = false;
        p = plan_care(slot, stance == STANCE_DEFENSIVE ? 70 : 50, &dry, &last);
        if (last) return (p = plan_cure(slot, k_stone, nullptr, k_stone)).kind != Plan::NONE ? p : strike(slot, stance, first);
        // a Limit that heals them does it for nothing
        if (limit.kind == LimitPick::HEAL && (p.kind != Plan::REVIVE || limit.revives)) return Plan{};
        if (p.kind != Plan::NONE) return p;
        if (limit.kind == LimitPick::CURE) return Plan{};
        bool dry_cure = false;
        // low on MP not for Poison and Darkness
        if ((p = plan_cure(slot, ends ? k_stone : low ? 35 : 1, &dry_cure, ends ? k_stone : 15)).kind != Plan::NONE) return p;
        dry |= dry_cure;
        if (dry && (p = plan_ether(slot, stance, caster)).kind != Plan::NONE) return p;
        if (stance == STANCE_DEFENSIVE && !low && !g_guarded[slot] && !ends && !nearly_won(slot)) {
            if ((p = plan_support(slot, S_BARRIERS)).kind != Plan::NONE) return p;
            if ((p = plan_support(slot, S_REGEN)).kind != Plan::NONE) return p;
        }
    }
    // an Ether first, when MP is low; not for a Limit, unless it would do nothing and this is a caster
    if (low && (ready ? caster && limit.kind == LimitPick::WASTED : stance != STANCE_ATTACK) && (p = plan_ether(slot, stance, caster)).kind != Plan::NONE) return p;
    return strike(slot, stance, first);
}

// The list is open: is the entry still what was chosen, and does the game let it be used?
bool plan_entry_ok(int slot, const Plan &p) {
    if (p.window == k_win_item) {
        const uint32_t e = k_items + 6 * p.index;
        return rd<uint16_t>(e) == p.id && rd<uint8_t>(e + 2) && !(rd<uint8_t>(e + 4) & 2) && to_spare(stock_of(p.id));
    }
    const uint32_t e = k_rec + k_rec_stride * (uint32_t)slot + (p.window == k_win_magic ? 0x108 : 0x348) + 8 * p.index;
    return rd<uint8_t>(e) == p.id && !(rd<uint8_t>(e + 6) & 2);
}
// ... and whom it was meant for, still in need of it?
bool plan_target_ok(const Plan &p) {
    if (p.window == k_win_item && !items_allowed()) return false;
    // the whole side is the group the game's hand is in, once there is one
    const int hand = rd<int16_t>(k_state) == 0 && rd<uint8_t>(k_tgt_actor) >= 4 && rd<uint8_t>(k_tgt_actor) < 10 ? rd<uint8_t>(k_tgt_actor) : p.target;
    const unsigned to = !p.all ? 1u << p.target : p.kind == Plan::OFFENSE ? group_of(hand) & enemies_up() : p.members;
    const AttackData a = attack_data(p.window == k_win_item ? 0 : (p.window == k_win_eskill ? 0x48 : 0) + p.id);
    const bool reflects = p.window != k_win_item && !(a.special & 0x200);
    bool hurt = false;
    for (int i = 0; i < 10; i++) {
        if (!(to >> i & 1u) || actor(i).currentHP <= 0) continue;
        if (reflects && (actor(i).statusMask & S_REFLECT)) return false;
        if (p.kind == Plan::OFFENSE && takes_elements(a.elements, i) <= 0) return false;
        hurt |= actor(i).currentHP < actor(i).maxHP && !(actor(i).statusMask & (S_SHIELD | S_PEERLESS));
    }
    if (p.kind == Plan::OFFENSE) return p.all || actor(p.target).currentHP > 0;   // it can be aimed at until it is gone
    if (p.kind == Plan::HEAL && !hurt) return false;
    if (p.kind == Plan::ETHER) return actor(p.target).currentHP > 0 && actor(p.target).currentMP < actor(p.target).maxMP && !turn_ends_it(p.target, stance_now(p.target));
    const bool up = actor(p.target).currentHP > 0;
    if (p.window == k_win_item && p.kind == Plan::HEAL) return up && item_does((unsigned)p.id, p.target, p.target).hp > 0;
    if (p.kind == Plan::CURE) return up && (p.all || (actor(p.target).statusMask & p.cures));
    return p.kind == Plan::REVIVE ? !up : up;
}
