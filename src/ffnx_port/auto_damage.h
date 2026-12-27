// auto_damage.h - what an attack will do, for auto battle (battle_menu.cpp includes this inside its
// namespace, after auto_stance.h's reach): the damage of a member's Attack or spell, and the HP each
// enemy will have left once what the party has chosen has happened.
//
// The formulas are the game's (1.02 US; 0x5DE5DF physical, 0x5DE9B8 magic, 0x5DE8F4 the split, 0x5DAA92
// the cap), with the lowest roll (0xF01 / 0x1000) and no critical, so an enemy counted as felled is.
// An actor (k_actors, 0x68 each) has +4 state (0x20 defending, 0x40 back row, 0x100 / 0x200 takes no
// physical / magic, 0x4000 is always missed), +0xD attack, +0xF defence %, +0x12 back attack in eighths,
// +0x14 dexterity, +0x20 / +0x22 defence and magic defence of 512, +0x4D magic evade; its record
// (0x9A8B10, 0x44 each) +0x20 the battle's changes to them in %, +0x34 the statuses it can't get or lose.
#pragma once

constexpr uint32_t k_actor2 = 0x9A8B10, k_actor2_stride = 0x44;
constexpr uint32_t S_SADNESS = 1u << 4, S_FURY = 1u << 5, S_SMALL = 1u << 12, S_DARKNESS = 1u << 26;
constexpr uint32_t S_OPEN = 0x2404445;           // asleep, stopped, ...: a physical hit can't miss
constexpr uint32_t S_OPEN_MAGIC = 0x2004445;

uint32_t at(int i, unsigned offset) { return k_actors + k_actor_stride * (uint32_t)i + offset; }
int changed(int i, int value, int which) {
    return value + value * (int)rd<int8_t>(k_actor2 + k_actor2_stride * (uint32_t)i + 0x20 + (uint32_t)which) / 100;
}

// How much of these elements' damage an enemy takes now: 2 weak, 1, 0.5 half, 0 none, -1 it absorbs them.
double takes_elements(unsigned elements, int enemy) {
    const uint32_t now = k_actors + k_actor_stride * (uint32_t)enemy;   // some change what they absorb (0x433580)
    const bool shield = actor(enemy).statusMask & S_SHIELD;
    if (elements & (rd<uint16_t>(now + 0x26) | (shield ? 0x1FFu : 0u))) return -1;
    if (elements & (rd<uint16_t>(now + 0x54) | (shield ? 0x7E00u : 0u))) return 0;
    const unsigned type = actor(enemy).index;
    if (type >= 3) return 1;
    const uint32_t r = k_scene_types + 0xB8 * type;
    double takes = 1;
    bool weak = false;
    for (int k = 0; k < 8; k++) {
        const unsigned element = rd<uint8_t>(r + 0x28 + k), rate = rd<uint8_t>(r + 0x30 + k);
        if (element > 15 || !(elements >> element & 1u)) continue;
        if (rate == 6 || rate == 7) return -1;
        if (rate == 5) takes = 0;
        else if (rate == 4) takes = std::min(takes, 0.5);
        else if (rate == 0 || rate == 2) weak = true;
    }
    return weak && takes == 1 ? 2 : takes;
}

// The enemies the member's weapon does nothing to, or heals, a bit an actor.
unsigned unhurt_by_weapon(int slot) {
    unsigned none = 0;
    for (int e = 4; e < 10; e++)
        if ((rd<uint32_t>(at(e, 4)) & 0x4100) || (actor(e).statusMask & (S_PETRIFY | S_PEERLESS)) || takes_elements(weapon_elements(slot), e) <= 0) none |= 1u << e;
    return none;
}

struct Damage { int hp = 0; bool sure = false; double chance = 1; };   // sure: it hits and does at least this; chance: of a hit
Damage damage_done(double d, uint32_t status, uint32_t barrier, bool shared, double takes, bool sure) {
    if (status & S_SADNESS) d *= 0.7;
    if (shared) d = d * 2 / 3;
    if (status & barrier) d /= 2;
    d = std::floor(d * 0xF01 / 0x1000) * takes;
    return { (int)std::clamp(d, 1.0, 9999.0), sure };
}

// One hit of a member's weapon. all: a command that hits everyone (Slash-All), whatever the rows.
Damage weapon_damage(int slot, int enemy, bool all = false) {
    const auto &c = actor(slot), &e = actor(enemy);
    const uint32_t w = k_weapons + k_weapon_stride * (uint32_t)slot, state = rd<uint32_t>(at(enemy, 4));
    const double takes = takes_elements(weapon_elements(slot), enemy);
    if (takes <= 0 || (state & 0x4100) || (e.statusMask & (S_PETRIFY | S_PEERLESS)) || (c.statusMask & S_SMALL)) return {};
    if (out_of_reach(slot, weapon_elements(slot)) >> enemy & 1u) return {};
    double power = 16;
    switch (rd<uint8_t>(w + 2)) {                      // the last weapons have rules of their own
    case 0x11: case 0xA0: case 0xA1: case 0xA2: break;   // these three only ever do more
    case 0xA3: power = e.level; break;
    case 0xA4: power = 1 + 48.0 * c.currentHP / std::max<int>(1, c.maxHP); break;
    case 0xA5: power = 1 + 48.0 * c.currentMP / std::max<int>(1, c.maxMP); break;
    case 0xA6: case 0xA8: power = 1; break;            // by AP, by the Limit gauge: the least it can be
    case 0xA7: power = 10; break;
    default: return {};
    }
    const int dex = rd<uint8_t>(at(slot, 0x14));
    int hit = rd<uint8_t>(w + 3);
    if (c.statusMask & S_DARKNESS) hit /= 2;
    hit += changed(slot, dex, 5) / 4 + changed(slot, rd<uint8_t>(at(slot, 0xF)) + dex / 4, 4) - changed(enemy, rd<uint8_t>(at(enemy, 0xF)), 4);
    if (c.statusMask & S_FURY) hit -= hit * 3 / 10;
    const bool sure = (hit > 95 || (e.statusMask & S_OPEN)) && (rd<uint16_t>(w + 0x12) & 0x81) == 0x81;
    const int a = changed(slot, rd<uint8_t>(at(slot, 0xD)), 0), level = c.level;
    double d = (double)(a + (a + level) / 32 * (a * level / 32)) * (512 - std::min(512, changed(enemy, rd<uint16_t>(at(enemy, 0x20)), 2))) * power / 8192;
    if (!all && (rd<uint8_t>(w) & 0x20) && ((rd<uint32_t>(at(slot, 4)) | state) & 0x40)) d /= 2;   // a short weapon, a back row
    if (state & 0x20) d /= 2;
    if (c.statusMask & S_FROG) d /= 4;
    d = d * std::min<int>(8, rd<uint8_t>(at(enemy, 0x12))) / 8;     // back attacks not counted on
    Damage done = damage_done(d, e.statusMask, 1u << 16, all, takes, sure);
    done.chance = e.statusMask & S_OPEN ? 1 : std::clamp(hit, 0, 100) / 100.0;
    return done;
}

// One hit of a Limit of a member's (auto_limits.h has its row): as weapon_damage, with what is its own. It can't miss.
Damage limit_damage(int slot, int enemy, int power, unsigned elements, unsigned special, bool shared) {
    const auto &c = actor(slot), &e = actor(enemy);
    const uint32_t state = rd<uint32_t>(at(enemy, 4));
    const double takes = takes_elements(elements, enemy);
    if (!(special & 1) || takes <= 0 || (state & 0x4100) || (e.statusMask & (S_PETRIFY | S_PEERLESS)) || (c.statusMask & S_SMALL)) return {};
    const int a = changed(slot, rd<uint8_t>(at(slot, 0xD)), 0), level = c.level;
    const int defence = special & 0x400 ? std::min(512, changed(enemy, rd<uint16_t>(at(enemy, 0x20)), 2)) : 0;
    double d = (double)(a + (a + level) / 32 * (a * level / 32)) * (512 - defence) * power / 8192;
    if (!(special & 0x2000)) d *= 2;
    if (state & 0x20) d /= 2;
    if (c.statusMask & S_FROG) d /= 4;
    d = d * std::min<int>(8, rd<uint8_t>(at(enemy, 0x12))) / 8;
    return damage_done(d, e.statusMask, 1u << 16, shared, takes, true);
}

// One cast of an attack spell; shared: at more than one of them. quadra: the first of its four casts.
Damage magic_damage(int slot, int attack, int enemy, bool shared, bool quadra) {
    const auto &c = actor(slot), &e = actor(enemy);
    const AttackData a = attack_data(attack);
    const uint32_t state = rd<uint32_t>(at(enemy, 4));
    const double takes = takes_elements(a.elements, enemy);
    if ((a.formula & 0xF) != 2 || takes <= 0 || (state & 0x4200) || (e.statusMask & (S_PETRIFY | S_PEERLESS))) return {};
    if ((e.statusMask & S_REFLECT) && !(a.special & 0x200)) return {};
    if (out_of_reach(slot, a.elements) >> enemy & 1u) return {};
    int hit = rd<uint8_t>(k_attacks + 0x1C * (uint32_t)attack);
    bool sure = a.formula == 0x22 && (a.special & 0x85) == 0x85 && !(a.target & 0x80);
    double chance = 1;
    if (hit != 255 && !(e.statusMask & S_OPEN_MAGIC)) {
        if (c.statusMask & S_FURY) hit -= hit * 3 / 10;
        const int evades = rd<uint8_t>(at(enemy, 0x4D));
        hit += (int)c.level - (int)e.level / 2;
        sure &= evades <= 5 && hit > 95;
        chance = std::clamp(hit, 0, 100) / 100.0 * (100 - std::min(evades, 100)) / 100;
    }
    const int defence = a.special & 0x400 ? std::min(512, changed(enemy, rd<uint16_t>(at(enemy, 0x22)), 3)) : 0;   // Ultima goes through it (0x5DBC26)
    double d = 6.0 * (changed(slot, c.magAtk, 1) + c.level) * (512 - defence) * a.power / 8192;
    if (quadra) d /= 2;
    Damage done = damage_done(d, e.statusMask, 1u << 17, shared && !quadra && (a.target & 0xC) != 4, takes, sure);
    done.chance = chance;
    return done;
}

// ---- what the party has already chosen ----
// HP goes down in the same call that takes an action out of the queue (0x435789, 0x5DF1A8), so the HP
// an enemy will have is the HP it has less what the waiting actions are sure to do. An action for one
// that has fallen goes to anybody, so it counts only when a single enemy is left.
struct Enemies { unsigned up = 0; int left[10] = {}; unsigned standing = 0; };   // standing: up, and not felled by what waits
Enemies enemies_after(int self) {
    Enemies f;
    f.up = enemies_up();
    for (int i = 4; i < 10; i++) f.left[i] = f.up >> i & 1u ? (int)actor(i).currentHP : 0;
    const bool alone = f.up && !(f.up & (f.up - 1));
    for (int s = 0; s < 3; s++) {
        if (s == self || !in_party(s) || actor(s).currentHP <= 0 || (actor(s).statusMask & (S_HELPLESS | S_BERSERK))) continue;
        Action w[4];
        const int n = actions_waiting(s, w, 4);
        for (int k = 0; k < n; k++) {
            const unsigned to = w[k].targets & 0x3F0u;
            const bool several = to & (to - 1);
            if (!to || (w[k].targets & 0xFu)) continue;
            for (int e = 4; e < 10; e++) {
                if (!(f.up >> e & 1u) || (!alone && !(to >> e & 1u))) continue;
                Damage d;
                int hits = 1;
                switch (w[k].command) {
                case 0x01: case 0x11: d = weapon_damage(s, e); break;
                case 0x18: d = weapon_damage(s, e, true); break;
                case 0x19: d = weapon_damage(s, e); hits = 2; break;
                case 0x02: case 0x15: case 0x0D: {
                    const int first = w[k].command == 0x0D ? 0x48 : 0;
                    if (first + w[k].attack >= 128) break;
                    if (actor(s).statusMask & (S_SILENCE | S_FROG)) break;
                    if (attack_data(first + w[k].attack).cost > actor(s).currentMP) break;
                    const bool quadra = !first && has_quadra(s, w[k].attack);
                    d = magic_damage(s, first + w[k].attack, e, several, quadra);
                    if (quadra) d.sure &= !(f.up & (f.up - 1));   // each cast goes to any of them
                    break;
                }
                case 0x14: {
                    // sure on one enemy, or on all; not when each hit goes to any of them (Meteorain), nor the reels
                    int i = 0;
                    while (i < 3 && rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)s + 0xAC + (uint32_t)i) != w[k].attack) i++;
                    const uint32_t q = k_limits + k_rec_stride * (uint32_t)s + 0x1C * (uint32_t)i;
                    if (i == 3 || reels(s) || (rd<uint8_t>(q + 0xE) & 0xF) != 1 || ((rd<uint8_t>(q + 0xC) & 0x80) && !alone)) break;
                    d = limit_damage(s, e, rd<uint8_t>(q + 0xF), limit_elements(s, i), rd<uint16_t>(q + 0x1A), several && !(rd<uint8_t>(q + 0xC) & 0x80));
                    if (!rd<uint8_t>(q + 0xF)) d = {};
                    if (!rd<uint8_t>(q + 0x12)) hits = std::max<int>(1, rd<uint8_t>(q + 0x13));
                    break;
                }
                default: break;
                }
                if (d.sure) f.left[e] -= d.hp * hits;
            }
        }
    }
    for (int i = 4; i < 10; i++) if (f.left[i] > 0) f.standing |= 1u << i;
    if (!f.standing) {                         // all as good as felled: as they are now, somebody has to be aimed at
        f.standing = f.up;
        for (int i = 4; i < 10; i++) if (f.up >> i & 1u) f.left[i] = actor(i).currentHP;
    }
    return f;
}

// Whom to attack: of `can` (a bit an actor), the one nearest to falling, by how many hits it takes.
// `hand`: where the game's hand is, for a draw.
int weapon_target(int slot, unsigned can, int hand) {
    const Enemies f = enemies_after(slot);
    const unsigned hurt = can & ~unhurt_by_weapon(slot);
    if (hurt) can = hurt;
    if (can & f.standing) can &= f.standing;
    int best = -1, best_hits = 0;
    for (int k = 0; k < 7; k++) {
        const int e = k ? 3 + k : hand;        // the hand's first, then 4 to 9
        if (e < 4 || e > 9 || !(can >> e & 1u)) continue;
        const Damage d = weapon_damage(slot, e);
        const int hits = d.hp ? (std::max(1, f.left[e]) + d.hp - 1) / d.hp : 1000000;
        if (best < 0 || hits < best_hits || (hits == best_hits && f.left[e] < f.left[best])) { best = e; best_hits = hits; }
    }
    return best;
}
double usual_power(int slot) {
    const uint8_t rule = rd<uint8_t>(k_weapons + k_weapon_stride * (uint32_t)slot + 2);
    return rule == 0xA6 || rule == 0xA8 ? 16 : rule == 0xA7 ? 1.6 : 1;
}
// The HP the member's first command takes off the enemies, a round of theirs, by how often it hits (half as often in
// Darkness); whole: not only what they have left; usual: the last weapons whose power weapon_damage puts at the least it
// can be (by AP, the Limit gauge, those felled) count as any other weapon.
int first_command_does(int slot, bool whole, bool usual = false) {
    const double more = usual ? usual_power(slot) : 1;
    const Enemies f = enemies_after(slot);
    const unsigned id = first_command(slot), can = f.up & ~out_of_reach(slot, weapon_elements(slot));
    const int e = weapon_target(slot, can, -1), hits = id == 0x19 ? 2 : id == 0x1B ? 4 : 1;   // 2x-Cut, 4x-Cut
    int left = 0;
    if (id == 0x18 || id == 0x1A) {            // Slash-All; Flash: Death at half the weapon's hit rate (0x5CA651)
        double total = 0;
        unsigned near = 0;                     // those "all" reaches, in a pincer attack
        for (int i = 4; i < 10 && !near; i++) if (f.up >> i & 1u) near = group_of(i);
        for (int i = 4; i < 10; i++) {
            if (!(can & near & 1u << i)) continue;
            const Damage d = weapon_damage(slot, i, true);
            const int has = std::max(0, f.left[i]);
            if (id == 0x1A) total += d.hp && can_get(i, 1) ? has * d.chance / 2 : 0;
            else total += d.chance * (whole ? d.hp * more : std::min(d.hp * more, (double)has));
        }
        return (int)total;
    }
    if (e < 0) return 0;
    if (id == 0x1B) { for (int i = 4; i < 10; i++) if (can >> i & 1u) left += std::max(0, f.left[i]); }
    else left = std::max(1, f.left[e]);
    const Damage d = weapon_damage(slot, e);
    return (int)(d.chance * (whole ? d.hp * more * hits : std::min(d.hp * more * hits, (double)left)));
}
// Next to a spell that does `spell`, the first command is as good as nothing: a caster turned Small, or armour.
bool hardly_hits(int slot, double spell) { return first_command_does(slot, true) * 20.0 < spell; }
// The HP of the enemy a plain Attack is sure to fell now, the most of them; 0: none.
int weapon_fells(int slot) {
    const Enemies f = enemies_after(slot);
    int most = 0;
    for (int e = 4; e < 10; e++) {
        if (!(f.standing >> e & 1u)) continue;
        const Damage d = weapon_damage(slot, e);
        if (d.sure && d.hp >= f.left[e]) most = std::max(most, f.left[e]);
    }
    return most;
}
// What an attack spell must take off the enemies to be worth its MP to one who is no caster: clearly more than the first
// command does for nothing. When that fells the enemy it goes to, who may have little left to lose, on whichever it does the most.
double to_beat(int slot) {
    const unsigned id = first_command(slot);
    double most = first_command_does(slot, false, true);
    if (id != 0x18 && id != 0x1A && id != 0x1B) {
        const Enemies f = enemies_after(slot);
        const int to = weapon_target(slot, f.up & ~out_of_reach(slot, weapon_elements(slot)), -1);
        const bool falls = to >= 0 && weapon_damage(slot, to).hp * usual_power(slot) * (id == 0x19 ? 2 : 1) >= f.left[to];
        for (int e = 4; falls && e < 10; e++) {
            if (!(f.standing >> e & 1u)) continue;
            const Damage d = weapon_damage(slot, e);
            most = std::max(most, d.chance * std::min(d.hp * usual_power(slot) * (id == 0x19 ? 2 : 1), (double)f.left[e]));
        }
    }
    return most / 0.9;
}
