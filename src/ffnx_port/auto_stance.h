// auto_stance.h - what auto battle does with a turn, by its stance (battle_menu.cpp includes this
// inside its namespace and carries the choice out through the game's own menu).
//
//   Attack only  the first command: Attack, or the Limit when it is ready
//   Aggressive   Limit, then the strongest attack spell no enemy it is aimed at resists, then Attack
//   Balanced     revive, heal below half HP, then Limit or Attack
//   Defensive    revive, heal below 70 %, Barrier / MBarrier, Regen, then Limit or Attack; never two
//                turns of barriers in a row, so it still attacks
//   Aerith, in all four: an attack spell wherever another would Attack, while she can cast any
//   nobody in reach (a flying enemy, Bottomswell), in all four: an attack spell where the member would
//                Attack or use a Limit that can't reach either; without one that works, Defend
//
// Only what the character has is used: Magic and Enemy Skill, by what the game's attack data says a
// spell does (so a mod's spells count as what they became), never items but Ether, on oneself, when
// MP is low. Attack spells (not Aerith's) and barriers stop there too, so what is left is for healing. Summons,
// W-Magic and Turbo Ethers are left to the player.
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

enum { STANCE_ATTACK, STANCE_AGGRESSIVE, STANCE_BALANCED, STANCE_DEFENSIVE, STANCE_COUNT };

constexpr uint32_t k_attacks = 0xDB9690, k_selectable = 0x9A889A, k_stale = 0x9A8B1E, k_stale_stride = 0x44;
constexpr uint32_t k_scene_types = 0x9A8E9C;                      // the enemies' records, 0xB8 bytes a type
constexpr uint32_t k_actors = 0x9AB0DC, k_actor_stride = 0x68;    // +0x26 absorbs, +0x54 takes nothing of (elements)
constexpr uint32_t S_SILENCE = 1u << 7, S_FROG = 1u << 11, S_PETRIFY = 1u << 14, S_REGEN = 1u << 15,
                   S_BARRIERS = 3u << 16, S_REFLECT = 1u << 18, S_SHIELD = 1u << 20, S_BERSERK = 1u << 23, S_PEERLESS = 1u << 24,
                   S_RESIST = 1u << 29, S_IMPRISONED = 1u << 31;
constexpr uint32_t S_HELPLESS = 1u << 2 | 1u << 6 | 1u << 10 | S_PETRIFY | 1u << 25 | S_IMPRISONED;   // asleep, confused, stopped, ..., paralysed
constexpr int k_ether = 3, k_white_wind = 0x4B;
constexpr int k_win_eskill = 4, k_win_item = 5, k_win_magic = 6;

struct Plan {
    enum Kind { NONE, HEAL, REVIVE, SUPPORT, OFFENSE, ETHER } kind = NONE;
    int window = 0, index = 0;     // the list and the entry in it
    int id = 0;                    // what must still be there: the spell's index, or the item's number
    int command = 0;               // the command that opens the list, as column * 4 + row
    int target = -1;               // the actor, also when `all` turns out not to be possible
    bool all = false;              // the whole side
    unsigned members = 0;          // the party members it reaches, a bit each
    int amount = 0;                // HP it is expected to give each of them
    uint32_t status = 0;           // statuses it gives them
    bool cancel = false;           // it can't be done any more: back to the commands
    int steps = 0;
};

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
struct Sent { Plan plan; long long until = 0; int mp = 0; bool cast = false, guarded = false; int hp[3] = {}; } g_sent[3];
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
        const uint32_t bad = S_HELPLESS | (o.plan.window == k_win_item ? 0 : S_SILENCE | S_FROG);
        bool over = now_ms() > o.until || !in_party(s) || actor(s).currentHP <= 0 || (actor(s).statusMask & bad);
        if (!o.cast && (int)actor(s).currentMP < o.mp) {
            o.cast = true;
            o.until = std::min(o.until, now_ms() + k_land_ms);
        }
        if (!o.cast) o.mp = actor(s).currentMP;      // an Ether meanwhile: the next fall counts
        for (int i = 0; i < 3; i++) {
            const int hp = actor(i).currentHP;
            if (o.cast && (o.plan.members >> i & 1u) && hp > o.hp[i]) over = true;
            o.hp[i] = hp;
        }
        if (over) o = Sent{};
    }
}

// A member as they will be once what the others chose has happened.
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
    a.up = a.hp > 0;
    return a;
}

int find_command(int slot, unsigned id) {
    for (int i = 0; i < 16; i++) if (rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0x4C + 6 * i) == id) return i;
    return -1;
}
bool command_blocked(int slot, int i) { return rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0x4C + 6 * i + 3) & 2; }
bool stale(int slot, unsigned bit) { return rd<uint8_t>(k_stale + k_stale_stride * (uint32_t)slot) & bit; }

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
// The Limit auto battle uses: the last one learned that gets to an enemy or is for the party; -1: none.
// Tifa's reels start with her first, and go on from there.
int limit_choice(int slot) {
    int pick = -1;
    for (int i = 0; i < 3; i++) {
        const uint8_t l = rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0xAC + i);
        if (l == 0x7F || l == 0xFF) break;
        if (!limit_learned(slot, i)) continue;
        const bool enemies = rd<uint8_t>(k_limits + k_rec_stride * (uint32_t)slot + 0x1C * (uint32_t)i + 0xC) & 2;
        if (!enemies || !reaches_nobody(slot, limit_elements(slot, i))) pick = i;
        if (reels(slot)) break;
    }
    return pick;
}
// The member's first command would be a lost turn.
bool first_is_lost(int slot, unsigned id) {
    if (id == 0x14) return enemies_up() && limit_choice(slot) < 0;
    return weapon_command(id) && reaches_nobody(slot, weapon_elements(slot));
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

bool can_cast(int slot, const Spell &s) {
    return !(actor(slot).statusMask & (S_SILENCE | S_FROG)) && (int)s.cost <= (int)actor(slot).currentMP && !command_blocked(slot, s.command);
}
// under a quarter; of 999 at most, HP<->MP makes it 9999
bool low_mp(int slot) { return (int)actor(slot).currentMP * 4 < std::min<int>(actor(slot).maxMP, 999); }

Plan to_plan(const Spell &s, int target, bool all) {
    Plan p;
    p.kind = s.kind; p.window = s.window; p.index = s.index; p.id = s.id; p.command = s.command; p.target = target; p.all = all;
    return p;
}

// The candidate that does the most; one that does nearly as much (within a tenth) for less MP is better.
struct Best {
    struct Option { Plan plan; double worth; unsigned cost; };
    std::vector<Option> options;
    void add(const Plan &p, double worth, unsigned cost) { if (worth > 0) options.push_back({ p, worth, cost }); }
    Plan pick() const {
        double most = 0;
        for (const Option &o : options) most = std::max(most, o.worth);
        const Option *b = nullptr;
        for (const Option &o : options)
            if (o.worth >= most * 0.9 && (!b || o.cost < b->cost || (o.cost == b->cost && o.worth > b->worth))) b = &o;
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

// Revive, else heal those under pct % of their HP. dry: only MP is missing, and an Ether can help.
Plan plan_care(int slot, int pct, bool *dry) {
    Ally a[3];
    int fallen = -1;
    bool hurt = false, unpaid = false;
    const unsigned near = group_of(slot);
    for (int i = 0; i < 3; i++) {
        a[i] = ally(i, slot);
        if (!a[i].there) continue;
        if (a[i].up && (a[i].status & S_SHIELD)) a[i].there = false;     // no cure works on them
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
            p.members = 1u << who;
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
            if (helps(worst, p.amount)) add(heal, p, std::min(p.amount, a[worst].max - a[worst].hp));
        }
        if (s.several && needed && !bad) {     // All has few uses: only when it does clearly more
            Plan p = to_plan(s, worst, true);
            p.members = reach; p.amount = least;
            add(heal, p, s.one ? total * 0.8 : total);
        }
    });
    Plan p = revive.pick();
    if (p.kind == Plan::NONE) p = heal.pick();
    *dry = p.kind == Plan::NONE && unpaid;
    return p;
}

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
    return best.pick();
}

// How much of an attack's damage an enemy takes: 2 weak, 1, 0.5 half, 0 none, -1 absorbs it (or reflects it)
double enemy_takes(int slot, const Spell &s, int enemy) {
    if (out_of_reach(slot, s.data.elements) >> enemy & 1u) return 0;
    if (bounces(s, actor(enemy).statusMask)) return -1;
    // as it is now (0x433580): some change what they absorb during the battle
    const uint32_t now = k_actors + k_actor_stride * (uint32_t)enemy;
    const bool shield = actor(enemy).statusMask & S_SHIELD;
    if (s.data.elements & (rd<uint16_t>(now + 0x26) | (shield ? 0x1FFu : 0u))) return -1;
    if (s.data.elements & (rd<uint16_t>(now + 0x54) | (shield ? 0x7E00u : 0u))) return 0;
    const unsigned type = actor(enemy).index;
    if (type >= 3) return 1;
    const uint32_t r = k_scene_types + 0xB8 * type;
    double takes = 1;
    bool weak = false;
    for (int k = 0; k < 8; k++) {
        const unsigned element = rd<uint8_t>(r + 0x28 + k), rate = rd<uint8_t>(r + 0x30 + k);
        if (element > 15 || !(s.data.elements >> element & 1u)) continue;
        if (rate == 6 || rate == 7) return -1;
        if (rate == 5) takes = 0;
        else if (rate == 4) takes = std::min(takes, 0.5);
        else if (rate == 0 || rate == 2) weak = true;
    }
    return weak && takes == 1 ? 2 : takes;
}

// Aerith: her magic is strong and her Attack weak.
bool casts_first(int slot) { return ff7_externals.savemap && (unsigned char)ff7_externals.savemap->party_members[slot] == 3; }

// least: how much of its damage an enemy must take for a spell to be worth a turn
Plan plan_offense(int slot, double least = 1) {
    const unsigned mask = rd<uint16_t>(k_selectable);
    Best best;
    each_spell(slot, [&](const Spell &s) {
        if (s.kind != Plan::OFFENSE || !can_cast(slot, s)) return;
        int n = 0, who = -1;
        double total = 0, top = 0;
        bool bad = false;
        unsigned near = 0;                     // those "all" reaches
        for (int i = 4; i < 10; i++) {
            if (!(mask >> i & 1u) || actor(i).currentHP <= 0) continue;
            const double t = enemy_takes(slot, s, i);
            if (!near) near = group_of(i);
            if (near >> i & 1u) { n++; total += t; bad |= t < least; }
            if (t > top) { top = t; who = i; }
        }
        if (who < 0 || top < least) return;
        if (s.one) best.add(to_plan(s, who, false), s.data.power * top, s.cost);
        if (s.several && !bad) best.add(to_plan(s, who, true), s.data.power * (n > 1 ? total * 2 / 3 : total), s.cost);
    });
    return best.pick();
}

// Ether on oneself. Not when no spell the stance uses would come of it: none known, silenced, or
// Magic sealed (blocked although a spell could be paid for).
Plan plan_ether(int slot, int stance, bool caster) {
    if (actor(slot).statusMask & (S_SILENCE | S_FROG)) return Plan{};
    bool useful = false;
    each_spell(slot, [&](const Spell &s) {
        const bool wanted = s.kind == Plan::OFFENSE ? stance == STANCE_AGGRESSIVE || caster
                          : stance == STANCE_AGGRESSIVE ? false : s.kind == Plan::HEAL || s.kind == Plan::REVIVE || (stance == STANCE_DEFENSIVE && s.kind == Plan::SUPPORT);
        const bool sealed = command_blocked(slot, s.command) && (int)s.cost <= (int)actor(slot).currentMP;
        if (wanted && !sealed && (int)s.cost <= (int)actor(slot).maxMP) useful = true;
    });
    const int command = find_command(slot, 4);
    if (!useful || command < 0 || command_blocked(slot, command)) return Plan{};
    for (int i = 0; i < 320; i++) {
        const uint32_t e = k_items + 6 * i;
        if (rd<uint16_t>(e) != k_ether || !rd<uint8_t>(e + 2) || (rd<uint8_t>(e + 4) & 2)) continue;
        Plan p;
        p.kind = Plan::ETHER; p.window = k_win_item; p.index = i; p.id = k_ether; p.command = command; p.target = slot;
        return p;
    }
    return Plan{};
}

// The turn of the member in `slot`, whose first command is `first`; NONE: that command, as Attack only does
// (or Defend, when it is a lost turn).
Plan plan_turn(int slot, int stance, unsigned first) {
    if (stance < STANCE_ATTACK || stance >= STANCE_COUNT || !ff7_externals.battle_context || !in_party(slot)) return Plan{};
    const bool lost = first_is_lost(slot, first);
    const bool caster = casts_first(slot) || lost;      // magic is what there is
    if (stance == STANCE_ATTACK && !caster) return Plan{};
    const bool low = low_mp(slot);
    Plan p;
    bool dry = false;
    if (stance > STANCE_AGGRESSIVE) {
        p = plan_care(slot, stance == STANCE_DEFENSIVE ? 70 : 50, &dry);
        if (p.kind != Plan::NONE) return p;
        if (dry && (p = plan_ether(slot, stance, caster)).kind != Plan::NONE) return p;
        if (stance == STANCE_DEFENSIVE && !low && !g_guarded[slot]) {
            if ((p = plan_support(slot, S_BARRIERS)).kind != Plan::NONE) return p;
            if ((p = plan_support(slot, S_REGEN)).kind != Plan::NONE) return p;
        }
    }
    if (first == 0x14 && !lost) return Plan{};
    if (low && stance != STANCE_ATTACK) {
        p = plan_ether(slot, stance, caster);
        if (p.kind != Plan::NONE || !caster) return p;
    }
    if (stance != STANCE_AGGRESSIVE && !caster) return Plan{};
    p = plan_offense(slot);
    return p.kind == Plan::NONE && caster ? plan_offense(slot, 0.5) : p;
}

// The list is open: is the entry still what was chosen, and does the game let it be used?
bool plan_entry_ok(int slot, const Plan &p) {
    if (p.window == k_win_item) {
        const uint32_t e = k_items + 6 * p.index;
        return rd<uint16_t>(e) == p.id && rd<uint8_t>(e + 2) && !(rd<uint8_t>(e + 4) & 2);
    }
    const uint32_t e = k_rec + k_rec_stride * (uint32_t)slot + (p.window == k_win_magic ? 0x108 : 0x348) + 8 * p.index;
    return rd<uint8_t>(e) == p.id && !(rd<uint8_t>(e + 6) & 2);
}
// ... and whom it was meant for, still in need of it?
bool plan_target_ok(const Plan &p) {
    if (p.kind == Plan::OFFENSE) return true;
    const bool up = actor(p.target).currentHP > 0;
    return p.kind == Plan::REVIVE ? !up : up;
}
