// Frame rate "Original": the game paces itself, as on PC, by reading its clock in a loop until
// the frame's time is up (fps_limiter_field, _battle, _menu ...), which keeps a processor core
// busy for the whole wait. FFNx does not replace those limiters in this mode (it would no longer
// be the original timing), so here only the clock reads inside them are hooked:
//
//   - a wait is the reads between two presented frames (FFNx's Renderer::show counts them:
//     ff7r_present_count); each read site learns the time between the ends of its waits (the
//     frame period, e.g. 33.3 ms in the field);
//   - once that period is steady, and the game is polling (a second read right after the first),
//     the read sleeps until 2 ms before the wait is due to end; the game's own loop then spins
//     the last stretch and decides, as always, when the frame starts. (iOS wakes such sleeps up
//     to about 1.1 ms late; with only 1 ms to spare the game sometimes ended its wait late, and
//     as it counts each frame from there, Original ran at 29.5 instead of 30.)
//
// A read site that is not polling (one read per frame) never sleeps; an unsteady period (a mode
// change, a slow frame, a load) turns sleeping off until it is steady again.
//
// Added to the ffnx target and installed from ff7_opengl.cpp by tools/apply_metal_overlay.sh
// (FF7_IOS_ORIGINAL_PACING).
#include "recomp_types.h"

#include <chrono>
#include <cstdio>
#include <thread>

#include "cfg.h"
#include "ff7.h"
#include "patch.h"
#include "ff7_data.h"

extern "C" int ff7_platform_stats_on(void);
extern "C" int ff7_code_entry(uint32_t va);   // a lifted function starts here (ff7_overrides.c)
extern "C" void ff7_platform_stat_limiter(double, double, double, double, double, int, double);

// Frames presented so far (FFNx's Renderer::show, tools/apply_metal_overlay.sh): the limiters
// wait once per frame, so a new count starts a new wait. A plain counter is enough: bgfx is
// single-threaded here, so the game thread both presents and runs the limiters.
unsigned ff7r_present_count = 0;

namespace {

constexpr int kMaxSites = 32;

struct Site {
    unsigned frame = 0;       // the presented frame the current wait belongs to
    time_t last = 0;          // the latest read
    time_t phase_start = 0;   // the first read of the current wait
    time_t end_prev = 0;      // when the previous wait ended (its last read)
    time_t period[2] = {0, 0};
    int reads = 0;            // reads in the current wait
    bool slept = false;
    double sleep_req = 0, sleep_got = 0, late_max = 0;
    int sleeps = 0;
};

Site g_sites[kMaxSites];
double g_ms_per_count = 1e-6;   // QueryPerformanceCounter counts in ns here

time_t now_counts() {
    time_t t;
    qpc_get_time(&t);
    return t;
}

bool steady(const Site &s) {
    const time_t p = s.period[0], q = s.period[1];
    if (p <= 0 || q <= 0) return false;
    const double ms = (double)p * g_ms_per_count;
    if (ms < 5.0 || ms > 200.0) return false;
    const time_t d = p > q ? p - q : q - p;
    return (double)d <= 0.02 * (double)p;
}

uint32_t g_site_va[kMaxSites];

time_t paced_read(int i, time_t *dest) {
    Site &s = g_sites[i];
    time_t t = now_counts();
    const unsigned frame = ff7r_present_count;
    if (s.last == 0 || frame != s.frame) {   // a frame was presented since: a new wait
        s.frame = frame;
        if (s.last != 0) {   // the previous wait ended at its last read
            const time_t end = s.last;
            if (s.end_prev != 0) {
                s.period[1] = s.period[0];
                s.period[0] = end - s.end_prev;
                if (s.reads >= 2 && ff7_platform_stats_on())
                    ff7_platform_stat_limiter((double)s.period[0] * g_ms_per_count,
                                              (double)(s.phase_start - s.end_prev) * g_ms_per_count,
                                              (double)(end - s.phase_start) * g_ms_per_count,
                                              s.sleep_req, s.sleep_got, s.sleeps, s.late_max);
            }
            s.end_prev = end;
        }
        s.phase_start = t;
        s.reads = 0;
        s.slept = false;
        s.sleep_req = s.sleep_got = s.late_max = 0;
        s.sleeps = 0;
    }
    s.reads++;
    if (s.reads == 2 && !s.slept && steady(s)) {
        const time_t wake = s.end_prev + s.period[0] - (time_t)(2.0 / g_ms_per_count);
        if ((double)(wake - t) * g_ms_per_count > 0.5) {
            const double asked = (double)(wake - t) * g_ms_per_count;
            std::this_thread::sleep_for(std::chrono::microseconds((long long)(asked * 1000.0)));
            const time_t woke = now_counts();
            const double got = (double)(woke - t) * g_ms_per_count;
            s.sleep_req += asked;
            s.sleep_got += got;
            if (got - asked > s.late_max) s.late_max = got - asked;
            s.sleeps++;
            s.slept = true;
            t = woke;
        }
    }
    s.last = t;
    if (dest) *dest = t;
    return t;
}

template <int I> time_t paced_read_at(time_t *dest) { return paced_read(I, dest); }

template <int... I> struct Table {
    static constexpr time_t (*fns[sizeof...(I)])(time_t *) = {&paced_read_at<I>...};
};
template <int... I> constexpr time_t (*Table<I...>::fns[sizeof...(I)])(time_t *);

using Reads = Table<0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23,
                    24, 25, 26, 27, 28, 29, 30, 31>;

}  // namespace

// Installed when the frame rate is Original (ff7_opengl.cpp). Finds the calls to the game's
// clock (common_externals.get_time) inside its frame limiters and hooks each one.
void ff7r_original_pacing_init()
{
    LARGE_INTEGER f;
    if (QueryPerformanceFrequency(&f) && f.QuadPart > 0) g_ms_per_count = 1000.0 / (double)f.QuadPart;

    const uint32_t get_time = (uint32_t)(uintptr_t)common_externals.get_time;
    const uint32_t limiters[] = {
        ff7_externals.fps_limiter_swirl, ff7_externals.fps_limiter_battle, ff7_externals.fps_limiter_coaster,
        ff7_externals.fps_limiter_condor, ff7_externals.fps_limiter_field, ff7_externals.fps_limiter_highway,
        ff7_externals.fps_limiter_snowboard, ff7_externals.fps_limiter_worldmap, ff7_externals.fps_limiter_chocobo,
        ff7_externals.fps_limiter_submarine, ff7_externals.fps_limiter_credits, ff7_externals.fps_limiter_menu,
    };
    uint32_t sites[kMaxSites];
    int n = 0, functions = 0;
    for (uint32_t fn : limiters) {
        if (!fn || !get_time) continue;
        functions++;
        const uint8_t *code = (const uint8_t *)G2H(fn);
        // up to the next function: past it, a clock read belongs to other code
        for (uint32_t i = 0; i + 5 <= 0x400 && n < kMaxSites; i++) {
            if (i > 0 && ff7_code_entry(fn + i)) break;
            if (code[i] != 0xE8) continue;
            int32_t rel;
            memcpy(&rel, code + i + 1, 4);
            const uint32_t site = fn + i;
            if (site + 5 + (uint32_t)rel != get_time) continue;
            bool seen = false;
            for (int k = 0; k < n; k++) seen = seen || sites[k] == site;
            if (!seen) sites[n++] = site;
        }
    }
    for (int k = 0; k < n; k++) {
        g_site_va[k] = sites[k];
        replace_call_function(sites[k], Reads::fns[k]);
    }
    fprintf(stderr, "[pacing] Original: %d clock reads hooked in %d frame limiters:", n, functions);
    for (int k = 0; k < n; k++) fprintf(stderr, " 0x%08X", sites[k]);
    fprintf(stderr, "\n");
}
