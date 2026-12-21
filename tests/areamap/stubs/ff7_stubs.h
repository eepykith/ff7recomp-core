// The few things areamap.cpp takes from FFNx and the runtime, for tests/areamap: guest memory is a
// flat array here, and the game's variables are plain globals the test sets.
#pragma once
#include <cstdarg>
#include <cstdint>
#include <cstdio>
typedef uint8_t byte;
typedef uint16_t WORD;
extern uint8_t g_guest[];
#define G2H(va) ((void *)(g_guest + (uint32_t)(va)))
struct test_ff7_externals { byte **field_level_data_pointer; short *field_player_model_id; WORD *field_n_models; void *savemap; };
struct test_common_externals { WORD *current_field_id; };
extern test_ff7_externals ff7_externals;
extern test_common_externals common_externals;
extern char basedir[];
inline void ffnx_info(const char *, ...) {}
