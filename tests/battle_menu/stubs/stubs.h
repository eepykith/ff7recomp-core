// The few things battle_menu.cpp takes from FFNx and the runtime, for tests/battle_menu: guest
// memory is a flat array here, and the game's variables are plain globals the test sets.
#pragma once
#include <cstdint>
#ifdef __cplusplus
extern "C++" {
extern uint8_t g_guest[];
#define G2H(va) ((void *)(g_guest + (uint32_t)(va)))
enum { MODE_FIELD = 1, MODE_BATTLE = 2 };
struct game_mode { uint32_t driver_mode; };
struct savemap_char { uint16_t learned_limit_break; char current_limit_level; };
struct savemap { char party_members[4]; savemap_char chars[9]; };
struct test_actor { uint32_t statusMask; uint8_t index, level, magAtk; uint16_t currentMP, maxMP; int currentHP, maxHP; };
struct test_battle_context { test_actor actor_vars[10]; };
struct test_ff7_externals { struct savemap *savemap; test_battle_context *battle_context; char **kernel_1to9_sections; };
extern test_ff7_externals ff7_externals;
struct game_mode *getmode_cached();
inline void ffnx_info(const char *, ...) {}
}
#endif
