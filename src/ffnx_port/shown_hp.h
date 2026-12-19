// The HP the game's battle window shows (0x44-byte records at 0x9A8B14, +0x38) is kept in 16
// bits, so an enemy with more than 65535 HP (Emerald and Ruby Weapon, New Threat's bosses) reads
// wrapped there: 88000 reads 22464. Its HP in the battle context is whole, and the two are only a
// few hits apart: the shown one is the value with those 16 bits that lies just above it (damage
// waiting for its number), or just below when a heal is waiting (9999 at most). Android's fix
// for its GitHub #142.
#pragma once

inline int ff7_whole_shown_hp(int low, int hp, int max) {
    if (max <= 0xFFFF) return low;
    const int above = (low - hp) & 0xFFFF;
    const int v = hp + (above >= 0x10000 - 9999 && hp - (0x10000 - above) >= 0 ? above - 0x10000 : above);
    return v > max ? hp : v;
}

// For vibration, which works with the shown HP's value: a limit break or a summon can leave more
// damage waiting than the range above allows for (Knights of the Round: 13 x 9999). So follow the
// record from frame to frame (a number moves it by 9999 at most), and start again from the real
// HP while the battle settles, for another enemy, and whenever the two agree.
struct FF7ShownHp {
    int whole = 0, low = 0, max = 0;
    int follow(int now, int hp, int most, bool settling) {
        if (most <= 0xFFFF) { max = 0; return now; }
        if (settling || max != most || now == (hp & 0xFFFF)) whole = ff7_whole_shown_hp(now, hp, most);
        else whole += (short)(now - low);
        low = now;
        max = most;
        return whole;
    }
};
