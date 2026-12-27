// auto_limits.h - which Limit auto battle uses, and when it keeps it for later (battle_menu.cpp includes this
// inside its namespace, from auto_stance.h).
//
//   one for the party (Healing Wind, Pulse of Life, ...)   when they are hurt, fallen or gravely ill
//   one that does damage                                   the one that takes the most HP off the enemies as they are now
//   one that helps (Seal Evil, Fury Brand, Lunatic High)   when it does something, and no other does damage
//   one that takes the member out of the player's hands    not the healer's, and not for a fight that is nearly over
//
// A full gauge puts Limit in Attack's place, it fills no further, and it is kept from battle to battle. So one
// is kept only where a spell can be cast instead: one that would do nothing now, or a strong one on enemies a
// spell fells as well; against a boss a Limit that does damage never waits, nor does it in
// Balanced and Defensive (strike), whose MP is for healing.
//
// A Limit has a row of its own in the attack data's form (k_limits, 0x1C each; 0x91F6D4 in the exe): of the weapon it
// takes only the critical rate. +0xC target flags (2 the enemies, 4 several, 0x80 one of them anew for each
// hit), +0xE formula (low half: 1 physical, 4 a share of max HP, 8 all of it), +0xF power (16: an Attack), +0x11
// status chance, +0x12 / +0x13 an effect and its number (0: so many hits), +0x14 statuses, +0x1A special, inverted (0x400
// ignores defence, 0x2000 always critical).
#pragma once

double rounds_left(int slot);                  // auto_roles.h
bool is_healer(int slot);

// Does this fight count as a boss's? By the battle's own data:
//   a boss        the party can't run by the battle's own word (the escape counter of its setup is 9 or more; the flags at
//                 0x9A8760 and 0x9A88A6 also have the field's, on for some ordinary fights) and one of the enemies is
//                 immune to both Death and Slow-numb
//   a mini-boss   one immune to Death with 100 HP or more for each of its levels: Midgar Zolom, Dragon, Behemoth,
//                 Tonberry, and Emerald and Ruby, which one can run from; Zuu, Harpy and the other ordinary ones immune to
//                 it have less than half of that. Not in the arena, where HP is doubled, nor once it has fallen.
enum { NO_BOSS, MINI_BOSS, BOSS };
int boss_kind() {
    const bool no_run = rd<uint16_t>(0x9A8754) >= 9, arena = rd<uint16_t>(0x9A88A6) & 0x40;
    int kind = NO_BOSS;
    for (int e = 4; e < 10; e++) {
        const int hp = actor(e).maxHP;
        if (rd<uint8_t>(at(e, 8)) == 0xFF || hp <= 0) continue;
        const uint32_t immune = rd<uint32_t>(k_actor2 + k_actor2_stride * (uint32_t)e + 0x34);
        if (no_run && (immune & 0x2001) == 0x2001) return BOSS;
        if (!arena && (immune & 1) && actor(e).currentHP > 0 && hp >= 100 * std::max(1, (int)actor(e).level)) kind = MINI_BOSS;
    }
    return kind;
}
bool boss_fight() { return boss_kind() != NO_BOSS; }

bool someone_hurt(int self, int pct) {
    for (int i = 0; i < 3; i++) {
        const Ally a = ally(i, self);
        if (a.there && (!a.up || (long long)a.hp * 100 < (long long)a.max * pct)) return true;
    }
    return false;
}

struct Limit { int id = 0x7F; unsigned target, formula, power, chance, effect, number, special, elements; uint32_t status; };
Limit limit_at(int slot, int i) {
    const uint32_t q = k_limits + k_rec_stride * (uint32_t)slot + 0x1C * (uint32_t)i;
    Limit l;
    l.id = rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0xAC + (uint32_t)i);
    l.target = rd<uint8_t>(q + 0xC); l.formula = rd<uint8_t>(q + 0xE) & 0xF; l.power = rd<uint8_t>(q + 0xF); l.chance = rd<uint8_t>(q + 0x11);
    l.effect = rd<uint8_t>(q + 0x12); l.number = rd<uint8_t>(q + 0x13); l.status = rd<uint32_t>(q + 0x14);
    l.elements = limit_elements(slot, i); l.special = rd<uint16_t>(q + 0x1A);
    return l;
}
bool gives_status(const Limit &l) { return l.chance != 0xFF && !(l.chance & 0xC0); }
bool cures_status(const Limit &l) { return l.chance != 0xFF && (l.chance & 0xC0) == 0x40; }
bool sure_death(const Limit &l) { return gives_status(l) && l.chance == 0x3F && (l.status & 1); }
// Can this enemy get the statuses (Death by 0x434568: not through Resist, Death Force, Peerless or as stone; these are
// physical attacks, so not one that takes none)?
bool can_get(int e, uint32_t status) {
    const uint32_t immune = rd<uint32_t>(k_actor2 + k_actor2_stride * (uint32_t)e + 0x34), now = actor(e).statusMask;
    if (now & (S_RESIST | S_PEERLESS | S_PETRIFY)) return false;
    if ((status & 1) && ((rd<uint32_t>(at(e, 4)) & 0x5100) || (now & 1u << 28))) return false;
    return status & ~immune & ~now;
}

// The HP a Limit takes off an enemy that has `left`; several: more than one is aimed at.
double limit_does(int slot, const Limit &l, int e, int left, int up) {
    if (out_of_reach(slot, l.elements) >> e & 1u) return 0;
    const bool random = l.target & 0x80, several = (l.target & 4) && up > 1;
    if (sure_death(l) && can_get(e, 1)) return left;
    const int power = l.power ? (int)l.power : sure_death(l) && (l.target & 4) ? 50 : 0;   // Finishing Touch: a gale for those left
    if (l.formula != 1 || !power) return 0;
    const int hits = l.effect == 0 ? std::max(1u, l.number) : 1;
    const double d = limit_damage(slot, e, power, l.elements, l.special, several && !random).hp;
    return random ? d * hits / std::max(1, up) : d * hits;
}

// What a Limit that waits will give each it is for.
LimitGives limit_gives(int slot, unsigned id, int max) {
    LimitGives g;
    for (int i = 0; i < 3; i++) {
        const Limit l = limit_at(slot, i);
        if (l.id != (int)id || (l.target & 2)) continue;
        if (l.elements & 0x200) g.hp = l.formula == 8 ? max : l.formula == 4 ? (int)((long long)max * l.power / 32) : 0;
        if (cures_status(l)) { g.revives = l.status & 1; g.cures = l.status & ~1u; }
        return g;
    }
    return g;
}

struct LimitPick {
    enum Kind { NONE, HEAL, CURE, DAMAGE, HELP, LOSES, WASTED } kind = NONE;   // LOSES: the member acts alone from then on
    int i = -1;
    double worth = 0, whole = 0;               // HP it gives or takes off now; and what it could
    unsigned members = 0;
    int among = 1;                             // the enemies standing that it is shared out among
    bool revives = false;
    uint32_t cures = 0;
};
LimitPick limit_worth(int slot, int i) {
    LimitPick p;
    p.i = i; p.kind = LimitPick::WASTED;
    const Limit l = limit_at(slot, i);
    if (l.effect == 3 || (!(l.target & 2) && gives_status(l) && (l.status & S_BERSERK))) { p.kind = LimitPick::LOSES; return p; }
    if (!(l.target & 2)) {
        int others_low = 0, no_haste = 0, no_peerless = 0, n = 0;
        double most = 0;
        bool low = false, strips = false;
        for (int m = 0; m < 3; m++) {
            const Ally a = ally(m, slot);
            if (!a.there) continue;
            n++;
            most = std::max(most, (double)a.max);
            if (!a.up) {
                if (cures_status(l) && (l.status & 1)) { p.revives = true; p.worth += a.max; p.members |= 1u << m; }
                continue;
            }
            others_low += m != slot && rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)m + 0x1B) < 0xC0;
            no_haste += !(a.status & (1u << 8 | S_RESIST | S_PEERLESS)); no_peerless += !(a.status & (S_RESIST | S_PEERLESS));
            strips |= a.status & (S_RESIST | 1u << 28);
            const double gives = l.formula == 8 ? a.max : l.formula == 4 ? (double)a.max * l.power / 32 : 0;
            p.whole = std::max(p.whole, gives);
            if (gives > 0 && !(a.status & (S_SHIELD | S_PEERLESS))) {
                p.worth += std::min(gives, (double)(a.max - a.hp)); p.members |= 1u << m;
                low |= (long long)a.hp * 100 < (long long)a.max * 35;
            }
        }
        if ((l.formula == 4 || l.formula == 8) && (l.elements & 0x200)) {
            if (p.revives || low || (p.worth >= 0.6 * most && someone_hurt(slot, 65))) p.kind = LimitPick::HEAL;
            return p;
        }
        if (cures_status(l) && !strips) {
            double worst = 0;
            for (int m = 0; m < 3; m++) {
                const uint32_t s = still_ill(m, slot) & l.status;
                if (const double w = illness(m, s); w > worst) { worst = w; p.cures = s; }
            }
            if (worst >= 60) { p.kind = LimitPick::CURE; p.members = 7; }
            return p;
        }
        if (l.effect == 0x14 && others_low) p.kind = LimitPick::HELP;                              // Fury Brand
        if (gives_status(l) && (l.status & 1u << 8) && no_haste * 2 > n && rounds_left(slot) >= 2) p.kind = LimitPick::HELP;   // Lunatic High
        // Planet Protector: nothing heals them either while it lasts
        if (gives_status(l) && (l.status & S_PEERLESS) && no_peerless && boss_fight() && !someone_hurt(slot, 60)) p.kind = LimitPick::HELP;
        return p;
    }
    const Enemies f = enemies_after(slot);
    int up = 0;
    for (int e = 4; e < 10; e++) up += f.up >> e & 1u;
    const bool all = l.target & 4 || l.target & 0x80;
    bool stops = false;
    double beside = 0;
    for (int e = 4; e < 10; e++) {
        if (!(f.up >> e & 1u)) continue;
        const double d = limit_does(slot, l, e, actor(e).currentHP, up), now = f.standing >> e & 1u ? std::min(d, (double)f.left[e]) : 0;
        if (all) { p.worth += now; p.whole += d; } else { p.worth = std::max(p.worth, now); p.whole = std::max(p.whole, d); }
        if (l.effect == 0x1A) beside += std::min<double>(limit_damage(slot, e, 16, 0, 0xFFFF, up > 2).hp, std::max(0, f.left[e]));   // Blade Beam's sparks
        stops |= gives_status(l) && can_get(e, l.status & ~1u & 0x480);       // Seal Evil: Silence, Stop
    }
    if (all) { p.among = 0; for (int e = 4; e < 10; e++) p.among += f.standing >> e & 1u; }
    if (up > 1) { p.worth += beside * (up - 1) / up; p.whole += beside * (up - 1) / up; }
    if (p.worth > 0) p.kind = LimitPick::DAMAGE;
    else if (stops && !l.power) p.kind = LimitPick::HELP;
    return p;
}

// Every enemy it gets to takes nothing from this Limit, a blow like any Attack?
bool hurts_nobody(int slot, int i) {
    const Limit l = limit_at(slot, i);
    if (l.formula != 1 || !l.power || sure_death(l) || (reels(slot) && ff7_externals.savemap->party_members[slot] != 2)) return false;   // Tifa's all are blows
    const unsigned up = enemies_up(), near = up & ~out_of_reach(slot, l.elements);
    for (int e = 4; e < 10; e++)
        if ((near >> e & 1u) && !(rd<uint32_t>(at(e, 4)) & 0x4100) && !(actor(e).statusMask & (S_PETRIFY | S_PEERLESS)) && takes_elements(l.elements, e) > 0) return false;
    return up;
}
// Has the member learned Limit i of the list, and does it get to, and hurt, anybody it is for?
bool limit_usable(int slot, int i) {
    if (!limit_learned(slot, i)) return false;
    return !(rd<uint8_t>(k_limits + k_rec_stride * (uint32_t)slot + 0x1C * (uint32_t)i + 0xC) & 2) || (!reaches_nobody(slot, limit_elements(slot, i)) && !hurts_nobody(slot, i));
}
// The Limit for this turn; NONE: there is none that gets to anybody. Tifa's reels start with her first, and go on from there.
LimitPick limit_pick(int slot) {
    LimitPick best;
    const auto rank = [](const LimitPick &p) {
        switch (p.kind) {
        case LimitPick::HEAL: return 6; case LimitPick::CURE: return 5; case LimitPick::DAMAGE: return 4;
        case LimitPick::HELP: return 3; case LimitPick::LOSES: return 2; case LimitPick::WASTED: return 1; default: return 0;
        }
    };
    for (int i = 0; i < 3; i++) {
        const uint8_t l = rd<uint8_t>(k_rec + k_rec_stride * (uint32_t)slot + 0xAC + i);
        if (l == 0x7F || l == 0xFF) break;
        if (!limit_usable(slot, i)) continue;
        LimitPick p = limit_worth(slot, i);
        if (reels(slot)) { p.kind = LimitPick::DAMAGE; return p; }       // made up as they stop
        const int a = rank(p), b = rank(best);
        // alike: what takes off the most, then what could, then the one learned last
        if (a > b || (a == b && (p.worth > best.worth * 1.001 || (p.worth >= best.worth * 0.999 && p.whole >= best.whole)))) best = p;
    }
    return best;
}
int limit_choice(int slot) { return limit_pick(slot).i; }

// Is the Limit better kept, now that a spell that takes `spell` HP off them can be cast instead?
bool limit_waits(int slot, const LimitPick &p, double spell) {
    if (spell <= 0) return false;
    if (p.kind == LimitPick::WASTED) return true;
    const double r = p.kind == LimitPick::DAMAGE ? 0 : rounds_left(slot);
    const bool soon_over = r > 0 && r < 2;
    if (p.kind == LimitPick::LOSES) return is_healer(slot) || soon_over;
    if (boss_kind() == BOSS || reels(slot)) return false;        // a mini-boss: kept for the next fight when it is nearly down
    if (p.kind == LimitPick::HELP) return soon_over;
    // one that hits several: when a spell fells one of them as well, and all of them are nearly down
    return p.kind == LimitPick::DAMAGE && p.whole >= p.worth * (p.among > 1 ? 3 : 2) && spell >= p.worth * 0.9 / std::max(1, p.among);
}
