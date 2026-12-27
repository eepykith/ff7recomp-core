// auto_roles.h - the Auto stance: which of the four a member fights in this turn (battle_menu.cpp includes
// this inside its namespace, after auto_stance.h).
//
//   someone fallen, badly hurt or with a grave status       the healer: Balanced
//   the party is losing a lot of HP, or the fight is long   the healer, and whoever can give Barrier: Defensive
//   nobody needs help                                       good attack magic and MP to spare: Aggressive
//   an easy fight, little MP, no such magic                 Attack only (a caster: Aggressive)
//
// There is one healer, the best of those who can (a member set to Balanced or Defensive before one on Auto),
// and they stay it until they can't or another is clearly better. Somebody else helps when the healer can't, would
// spend an item where they have the spell, has chosen already and it isn't enough, or is not up yet while someone is
// nearly down. What counts as a hard or an easy fight comes from the HP the party loses in a round and the rounds the
// enemies will last, so it holds for any enemy, a mod's too; each of these is left later than it is entered. A boss's
// (boss_fight) is hard from the first turn, so barriers come early, and more MP is spent on it than on an ordinary one.
#pragma once

struct Roles {
    int now[3] = { -1, -1, -1 };               // the stance each has now, -1: not on Auto, or no turn yet
    int healer = -1;
    bool heavy = false, hard = false, easy = false, boss = false;
    bool saving[3] = {};                       // their MP is kept for later
    int hp[3] = { -1, -1, -1 };                // as last seen
    double loss = 0, past[3] = {};             // HP the party lost, as parts of a member's: since the last choice, before each of the last three
    int ring = -1;                             // the ring of chosen actions, as last seen
} g_roles;

// Every frame: the HP lost, by the actions the party chooses, not by the clock (2x speed, Wait).
void roles_tick() {
    Roles &r = g_roles;
    for (int i = 0; i < 3; i++) {
        const int hp = in_party(i) ? (int)actor(i).currentHP : -1;
        if (hp >= 0 && r.hp[i] > hp) r.loss += std::min(1.0, (double)(r.hp[i] - hp) / actor(i).maxHP);
        r.hp[i] = hp;
    }
    const int in = (int)(rd<uint32_t>(k_ring_in) & 15);
    if (r.ring >= 0 && in != r.ring) { r.past[2] = r.past[1]; r.past[1] = r.past[0]; r.past[0] = r.loss; r.loss = 0; }
    r.ring = in;
}

bool is_able(int s) {
    return in_party(s) && actor(s).currentHP > 0 && (rd<uint16_t>(k_selectable) >> s & 1u) && !(actor(s).statusMask & (S_HELPLESS | S_BERSERK));
}
bool in_ready_line(int s) {
    for (uint32_t k = 0; k < 16 && rd<uint8_t>(k_ready + k) != 0xFF; k++) if (rd<uint8_t>(k_ready + k) == s) return true;
    return false;
}

// How many rounds of the party the enemies will last; 0: not known.
double rounds_left(int slot) {
    const Enemies f = enemies_after(slot);
    double each = 0;
    int able = 0;
    for (int s = 0; s < 3; s++) {
        if (!is_able(s)) continue;
        int most = first_command_does(s, true);
        each_spell(s, [&](const Spell &p) {
            if (p.kind != Plan::OFFENSE || !can_cast(s, p) || low_mp(s)) return;
            const bool quadra = p.window == k_win_magic && has_quadra(s, p.id);
            for (int e = 4; e < 10; e++) if (f.up >> e & 1u) most = std::max(most, magic_damage(s, p.attack, e, false, quadra).hp * (quadra ? 4 : 1));
        });
        if (most) { each += most; able++; }
    }
    if (!able) return 0;
    each /= able;
    double hits = 0;
    for (int e = 4; e < 10; e++) if (f.up >> e & 1u) hits += std::ceil(std::max(0, f.left[e]) / each);
    return hits / able;
}

// A round of the party's is all the enemies have left, by what each does when nobody needs help: no time for barriers.
// Only a caster's attack spells count, and those of one on Aggressive; the others don't cast theirs.
bool nearly_won(int slot) {
    const Enemies f = enemies_after(slot);
    int all = 0, able = 0;
    for (int e = 4; e < 10; e++) if (f.standing >> e & 1u) all += f.left[e];
    if (!all) return false;
    if (first_command_does(slot, false) >= all) return true;                  // Slash-All
    const bool only = !(f.standing & (f.standing - 1));
    double each[10] = {}, hits = 0;
    for (int s = 0; s < 3; s++) {
        if (!is_able(s)) continue;
        able++;
        const int stance = stance_now(s);
        const bool casts = stance == STANCE_AGGRESSIVE || (stance > STANCE_ATTACK && casts_first(s));
        const unsigned id = first_command(s);
        const int keep = casts && casts_first(s) ? heal_reserve(s, stance) : 0;   // as strike does
        for (int e = 4; e < 10; e++) {
            if (!(f.standing >> e & 1u)) continue;
            const Damage d = weapon_damage(s, e, id == 0x18);
            double most = id == 0x1A ? 0 : d.hp * d.chance * (id == 0x19 ? 2 : 1);
            if (casts) each_spell(s, [&](const Spell &p) {
                if (p.kind != Plan::OFFENSE || !can_cast(s, p)) return;
                const bool quadra = p.window == k_win_magic && has_quadra(s, p.id);
                const Damage m = magic_damage(s, p.attack, e, false, quadra);
                const double does = m.hp * m.chance * (quadra ? 4 : 1);
                if (keep && !leaves(s, p, keep) && !(only && does >= f.left[e]) && !hardly_hits(s, does)) return;
                most = std::max(most, does);
            });
            each[e] += most;
        }
    }
    for (int e = 4; e < 10; e++) {
        if (!(f.standing >> e & 1u)) continue;
        if (each[e] <= 0) return false;
        hits += std::ceil(f.left[e] * able / each[e]);
    }
    return hits <= able;
}

void judge_fight(int slot) {
    Roles &r = g_roles;
    int n = 0, up = 0;
    for (int i = 0; i < 3; i++) if (in_party(i)) { n++; up += actor(i).currentHP > 0; }
    double loss = r.loss;
    for (int i = 0; i < std::clamp(up, 1, 3); i++) loss += r.past[i];
    r.heavy = loss >= (r.heavy ? 0.1 : 0.2) * std::max(1, n);
    const double rounds = rounds_left(slot);
    r.boss = boss_fight();
    if (rounds <= 0) { r.hard = r.boss; r.easy = false; return; }
    r.hard = r.boss ? rounds > 1.5 : rounds >= (r.hard ? 3.5 : 5);
    r.easy = !r.heavy && !r.boss && rounds <= (r.easy ? 2.5 : 1.5);
}

// How good a healer a member is now; 0: none.
double healing(int s) {
    const int stance = stance_of(s);
    if (!is_able(s) || (stance != STANCE_AUTO && stance != STANCE_BALANCED && stance != STANCE_DEFENSIVE)) return 0;
    double heal = 0;
    bool any = false, revives = false, cures = false, pays = false;
    const Ally self = ally(s, s);
    each_spell(s, [&](const Spell &p) {
        if (p.kind != Plan::HEAL && p.kind != Plan::REVIVE && p.kind != Plan::CURE) return;
        if ((int)p.cost > (int)actor(s).maxMP) return;
        any = true;
        pays |= can_cast(s, p);
        if (p.kind == Plan::HEAL) heal = std::max(heal, (double)std::min(9999, heal_amount(s, p, self)));
        revives |= p.kind == Plan::REVIVE; cures |= p.kind == Plan::CURE;
    });
    if (!any || (!pays && plan_ether(s, STANCE_BALANCED, false).kind == Plan::NONE)) return 0;
    double score = std::max(heal, 100.0) * (1 + 0.3 * revives + 0.15 * cures) * (0.5 + 0.5 * actor(s).currentMP / std::max<int>(1, actor(s).maxMP));
    return stance == STANCE_AUTO || heal <= 0 ? score : score + 1e6;
}
int choose_healer() {
    int best = -1;
    double most = 0, now = 0;
    for (int s = 0; s < 3; s++) {
        const double h = healing(s);
        if (h > most) { most = h; best = s; }
        if (s == g_roles.healer) now = h;
    }
    if (now <= 0 || most > now * 1.5) g_roles.healer = best;
    return g_roles.healer;
}

bool is_healer(int slot) { return choose_healer() == slot; }
bool now_healer(int slot) { return g_roles.healer == slot; }     // as last chosen
int stance_now(int slot) { return stance_of(slot) == STANCE_AUTO ? g_roles.now[slot] : stance_of(slot); }

// What this member can do now for those who need it, not counting those a waiting action helps; an Ether for a spell.
Plan help_of(int s, int pct) {
    if (!is_able(s)) return Plan{};
    bool dry = false;
    Plan p = plan_care(s, pct, &dry);
    if (p.kind == Plan::NONE) p = plan_cure(s, g_roles.easy || low_mp(s) ? 35 : 20, &dry, g_roles.easy ? 35 : 15);
    if (p.kind == Plan::NONE && dry) p = plan_ether(s, STANCE_BALANCED, false);
    return p;
}
bool can_help(int s, int pct) { return help_of(s, pct).kind != Plan::NONE; }
// This one has the spell where the healer would spend an item?
bool saves_item(int slot, int healer, int pct) {
    const Plan p = help_of(slot, pct);
    return p.kind != Plan::NONE && p.window != k_win_item && help_of(healer, pct).window == k_win_item;
}
bool someone_nearly_down(int self) {
    for (int i = 0; i < 3; i++) {
        const Ally a = ally(i, self);
        if (a.there && (!a.up || (long long)a.hp * 10 < (long long)a.max * 3)) return true;
    }
    return false;
}
// ... and one turn of the healer's isn't enough for all of those?
bool more_than_one_turn(int healer) {
    bool dry = false;
    const Plan p = plan_care(healer, 50, &dry);
    for (int i = 0; i < 3; i++) {
        const Ally a = ally(i, healer);
        if (a.there && !(p.members >> i & 1u) && (!a.up || (long long)a.hp * 10 < (long long)a.max * 3)) return true;
    }
    return false;
}
// Will the healer see to Barrier and the like?
bool gives_barriers(int s) {
    return s >= 0 && !low_mp(s) && (stance_of(s) == STANCE_AUTO || stance_of(s) == STANCE_DEFENSIVE) &&
           plan_support(s, S_BARRIERS | S_REGEN).kind != Plan::NONE;
}
bool has_chosen(int s) { Action w[4]; return actions_waiting(s, w, 4) > 0; }

// Is the best attack spell clearly better than an Attack?
bool good_magic(int slot, bool now, int after_ether) {
    // at least what Aggressive casts one for (to_beat)
    g_after_ether = after_ether;
    const Plan p = plan_offense(slot, 1, nullptr, to_beat(slot) * ((now ? 1.0 : 1.1) + (g_roles.hard ? 0 : 0.3)));
    g_after_ether = 0;
    return p.kind != Plan::NONE;
}

int role_of(int slot) {
    Roles &r = g_roles;
    g_support_turn[slot] = false;
    judge_fight(slot);
    const int healer = choose_healer();
    const bool tough = r.heavy || r.hard, low = low_mp(slot);
    bool dry = false, last = false;
    plan_care(slot, 50, &dry, &last);
    if (last) return STANCE_BALANCED;          // their turn ends it (strike)
    if (slot == healer) {
        if (tough) return STANCE_DEFENSIVE;
        if (can_help(slot, 50)) return STANCE_BALANCED;
        if (low && plan_ether(slot, STANCE_BALANCED, false).kind != Plan::NONE) return STANCE_BALANCED;
    } else if (can_help(slot, 50)) {
        if (healer < 0 || has_chosen(healer) || !can_help(healer, 50) || saves_item(slot, healer, 50) || (someone_nearly_down(slot) && (!in_ready_line(healer) || more_than_one_turn(healer)))) return STANCE_BALANCED;
    }
    if (slot != healer && tough && !low && !g_guarded[slot] && !turn_ends_it(slot) && !nearly_won(slot) && plan_support(slot, S_BARRIERS | S_REGEN).kind != Plan::NONE &&
        !gives_barriers(healer)) {
        dry = false;                           // Defensive heals as well, and that is the healer's; so no items either
        const SpellsOnly only;
        if (plan_care(slot, 70, &dry).kind == Plan::NONE && plan_cure(slot, 1, &dry).kind == Plan::NONE && !dry) {
            g_support_turn[slot] = true;
            return STANCE_DEFENSIVE;
        }
    }
    // the healer keeps half of theirs; against a boss it is there to be spent
    const double most = std::max<int>(1, std::min<int>(actor(slot).maxMP, 999)), keep = (slot == healer ? 0.5 : 0.25) * (r.boss ? 0.6 : 1);
    r.saving[slot] = actor(slot).currentMP / most < keep + (r.saving[slot] ? 0.15 : 0);
    if (low && first_is_lost(slot, first_command(slot)) && plan_ether(slot, STANCE_AGGRESSIVE, true).kind != Plan::NONE) return STANCE_AGGRESSIVE;
    if (casts_first(slot)) return STANCE_AGGRESSIVE;   // an Attack of theirs saves MP and does little else
    if (r.easy) return STANCE_ATTACK;
    const Plan ether = r.hard && low ? plan_ether(slot, STANCE_AGGRESSIVE, false) : Plan{};   // Aggressive drinks it first
    const int after = ether.kind == Plan::NONE ? 0 : mp_after(slot, ether);
    if (r.saving[slot] && after / most < keep) return STANCE_ATTACK;   // no Ether, or it would still be saved
    if (!good_magic(slot, r.now[slot] == STANCE_AGGRESSIVE, after)) return STANCE_ATTACK;
    r.saving[slot] = false;                    // the Ether is for casting, not to be kept in its turn
    return STANCE_AGGRESSIVE;
}

// Why Auto lets a member who could cast attack instead; "": there is nothing to tell.
const char *why_no_magic(int slot) {
    if (stance_of(slot) != STANCE_AUTO || (!g_roles.easy && !g_roles.saving[slot])) return "";
    bool could = false;
    each_spell(slot, [&](const Spell &s) { could |= s.kind == Plan::OFFENSE && can_cast(slot, s); });
    return !could ? "" : g_roles.easy ? "easy fight" : "saves MP";
}

// The stance for the turn of the member in `slot`.
int stance_for_turn(int slot) {
    const int set = stance_of(slot);
    if (set != STANCE_AUTO || !ff7_externals.battle_context || !in_party(slot)) return set;
    const int n = role_of(slot);
    if (n != g_roles.now[slot])
        ffnx_info("auto battle: slot %d on Auto: stance %d (healer %d%s%s%s)\n", slot, n, g_roles.healer, g_roles.heavy ? ", losing HP" : "",
                  g_roles.boss ? ", a boss" : g_roles.hard ? ", a long fight" : "", g_roles.easy ? ", an easy one" : "");
    return g_roles.now[slot] = n;
}
