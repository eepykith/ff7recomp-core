// FF7_IOS_BASED_MEMORY: guest addresses go through G2H (tools/based_memory_port.py)
/*
 * ff7_boot.c - boot and run the lifted ff7_en.exe (shared by the headless runner and the
 * Android app).
 *
 * Maps the PE at its own VAs (flat memory), reserves the guest heap arena and the
 * VirtualAlloc region, registers FF7's shims ahead of win32hle's, binds every import (an
 * unknown one to a self-naming stub, so the first missing import stops the run with its
 * name), then calls the lifted CRT entry on the calling thread.
 */
#define _GNU_SOURCE
#include <pthread.h>   /* ff7_guest_window_init (FF7_IOS_BASED_MEMORY) */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#ifndef MAP_FIXED_NOREPLACE
#if defined(__APPLE__)
#define MAP_FIXED_NOREPLACE MAP_FIXED
#else
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#endif
#if defined(__APPLE__) && !defined(MAP_NORESERVE)
#define MAP_NORESERVE 0  /* Apple MAP_NORESERVE */
#endif
#include "guest_alloc.h"
#include "host.h"
#include "win32hle.h"
#include "ff7_hle.h"
#include "ff7_boot.h"
#include "mods.h"

void ff7_install_crash_handler(void);
void ff7_start_watchdog(void);   /* ff7_crash.c, FF7_WATCHDOG=<s> */
int ff7_ffnx_attach(void);   /* src/ffnx_port/ffnx_boot.cpp (FF7_WITH_FFNX) */
void ff7_hext_apply_mods(void);   /* ff7_hext.cpp */
/* src/ffnx_port/ffnx_guest_static.cpp (moved where 0x6B000000 is taken, #36); weak: the
 * headless runner has no FFNx */
__attribute__((weak)) uint32_t ffnx_guest_static_base(void) { return 0x6B000000u; }

/* Where the guest heap arena and the VirtualAlloc region go. Their usual places,
 * [FF7_ARENA_LO, FF7_ARENA_HI) and [FF7_VM_LO, FF7_VM_HI), when both are free: on most devices
 * ART's Java heap ("dalvik-main space", 0x12C00000 + dalvik.vm.heapsize) ends below them.
 * A phone with a larger Java heap (1-1.5 GB) covers them; then both go into the largest free
 * gap in [FF7_LAYOUT_MIN, FF7_LAYOUT_MAX): the arena, then a 32 MB VirtualAlloc region at its
 * end. The game uses a few tens of MB of heap and 4 MB of VirtualAlloc (the CRT's heap). */
#define FF7_LAYOUT_MIN 0x01000000u   /* above the exe image (mapped after this) */
#define FF7_LAYOUT_MAX 0x80000000u   /* guest pointers stay positive as 32-bit ints */
#define FF7_VM_MOVED   0x02000000u   /* 32 MB */
#define FF7_ARENA_NEED 0x06000000u   /* 96 MB at least */
static int ff7_pick_layout(uint32_t *alo, uint32_t *ahi, uint32_t *vlo, uint32_t *vhi) {
    *alo = FF7_ARENA_LO; *ahi = FF7_ARENA_HI; *vlo = FF7_VM_LO; *vhi = FF7_VM_HI;
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    /* the occupied ranges below FF7_LAYOUT_MAX, in address order (maps is sorted) */
    static uint32_t occ[1024][2];
    int n = 0;
    char line[512];
    while (fgets(line, sizeof line, f) && n < 1024) {
        unsigned long long a, b;
        if (sscanf(line, "%llx-%llx", &a, &b) != 2 || a >= FF7_LAYOUT_MAX) continue;
        occ[n][0] = (uint32_t)a; occ[n][1] = (uint32_t)(b < FF7_LAYOUT_MAX ? b : FF7_LAYOUT_MAX); n++;
    }
    fclose(f);
    int clash = 0;
    for (int i = 0; i < n; i++)
        if (occ[i][0] < FF7_VM_HI && occ[i][1] > FF7_ARENA_LO) clash = 1;   /* arena and VM are adjacent */
    if (!clash) return 0;
    uint32_t best_lo = 0, best_hi = 0, at = FF7_LAYOUT_MIN;
    for (int i = 0; i <= n; i++) {
        uint32_t end = i < n ? occ[i][0] : FF7_LAYOUT_MAX;
        if (i < n && occ[i][1] <= at) continue;
        if (end > at && end - at > best_hi - best_lo) { best_lo = at; best_hi = end; }
        if (i < n && occ[i][1] > at) at = occ[i][1];
    }
    best_lo = (best_lo + 0xFFFFFu) & ~0xFFFFFu;   /* 1 MB aligned */
    best_hi &= ~0xFFFFFu;
    if (best_hi <= best_lo || best_hi - best_lo < FF7_ARENA_NEED + FF7_VM_MOVED) {
        fprintf(stderr, "[ff7] no room for the game's memory: [0x%08X,0x%08X) is in use and no free gap of 128 MB is left below 0x%08X\n",
                FF7_ARENA_LO, FF7_VM_HI, FF7_LAYOUT_MAX);
        return -1;
    }
    uint32_t arena = best_hi - best_lo - FF7_VM_MOVED;
    if (arena > FF7_ARENA_HI - FF7_ARENA_LO) arena = FF7_ARENA_HI - FF7_ARENA_LO;
    *alo = best_lo; *ahi = best_lo + arena;
    *vlo = *ahi; *vhi = *ahi + FF7_VM_MOVED;
    fprintf(stderr, "[ff7] [0x%08X,0x%08X) is in use (a large Java heap): game memory moved to [0x%08X,0x%08X)\n",
            FF7_ARENA_LO, FF7_VM_HI, *alo, *vhi);
    return 0;
}

/* FF7_IOS_BASED_MEMORY: native arm64 keeps a 4 GB PAGEZERO, so the guest's 32-bit space is a
 * window at g_mem_base. 4 GB aligned: a host pointer into it truncates to its guest address.
 * Only [0, FF7_LAYOUT_MAX) is reserved, PROT_NONE until mapped; page 0 never is. Idempotent;
 * a no-op in flat builds. */
int ff7_guest_window_init(void) {
#ifdef FF7_BASED_MEMORY
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static int rc = 1;
    pthread_mutex_lock(&lock);
    if (rc == 1) {
        const uintptr_t span = FF7_LAYOUT_MAX, align = (uintptr_t)1 << 32;
        uint8_t *r = (uint8_t *)mmap(NULL, span + align, PROT_NONE,
                                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (r == MAP_FAILED) {
            perror("[ff7] reserve guest window");
            rc = -1;
        } else {
            uintptr_t b = ((uintptr_t)r + align - 1) & ~(align - 1), end = (uintptr_t)r + span + align;
            if (b > (uintptr_t)r) munmap(r, b - (uintptr_t)r);
            if (end > b + span) munmap((void *)(b + span), end - (b + span));
            g_mem_base = (ptrdiff_t)b;
            fprintf(stderr, "[ff7] guest window 0x%llx (+0x%llx), based memory\n",
                    (unsigned long long)b, (unsigned long long)span);
            rc = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return rc;
#else
    return 0;
#endif
}

/* How long each part of the start took, in ff7.log (issue #76: slow starts with mods on an SD card). */
long long ff7_boot_t0;      /* when the start began; quickboot.cpp logs the first screens against it */
static long long boot_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int ff7_boot_and_run(const char *game_dir) {
    const long long t0 = ff7_boot_t0 = boot_ms();
    if (chdir(game_dir) != 0) {
        perror("[ff7] chdir to game dir");
        return 66;
    }
    ff7_install_crash_handler();
    ff7_start_watchdog();
    /* 7th Heaven mods: <game>/../mods/profile.xml (the launcher writes it), archive entries
     * extracted to <game>/../modcache on first use. No profile = no mods. */
    {
        char cwd[1024], profile[1100], cache[1100];
        if (getcwd(cwd, sizeof cwd)) {
            char *slash = strrchr(cwd, '/');
            if (slash) *slash = 0;
            snprintf(profile, sizeof profile, "%s/mods/profile.xml", cwd);
            snprintf(cache, sizeof cache, "%s/modcache", cwd);
            ff7_mods_load(profile, cache);
        }
    }
    const long long t_mods = boot_ms();
    uint32_t arena_lo, arena_hi, vm_lo, vm_hi;
    /* Test: FF7_SIMULATE_HEAP_MB=1024 occupies what a device with that Java heap size has
     * mapped (0x12C00000 + size), as on phones whose heap reaches into the arena. */
    if (getenv("FF7_SIMULATE_HEAP_MB")) {
        uint32_t end = 0x12C00000u + (uint32_t)atoi(getenv("FF7_SIMULATE_HEAP_MB")) * 0x100000u;
        if (end > FF7_ARENA_LO && end <= FF7_LAYOUT_MAX &&
            mmap((void *)G2H(FF7_ARENA_LO), end - FF7_ARENA_LO, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) != MAP_FAILED)
            fprintf(stderr, "[ff7] test: [0x%08X,0x%08X) occupied\n", FF7_ARENA_LO, end);
    }
    if (ff7_guest_window_init() != 0) return 70;   /* FF7_IOS_BASED_MEMORY */
    if (ff7_pick_layout(&arena_lo, &arena_hi, &vm_lo, &vm_hi) != 0) return 70;
    if (guest_alloc_init(arena_lo, arena_hi) != 0) return 70;
    if (ff7_virtual_init(vm_lo, vm_hi) != 0) return 70;
    fprintf(stderr, "[ff7] guest arena [0x%08X,0x%08X), FFNx block 0x%08X, game dir %s\n", arena_lo, arena_hi,
            ffnx_guest_static_base(), game_dir);

    ff7_hle_register();          /* FF7 shims first: a name here wins over win32hle */
    recomp_host_init();
    if (getenv("FF7_TRACE_IMPORTS")) win32hle_trace = 1;
    if (recomp_host_boot_permissive("ff7_en.exe") != 0) {
        fprintf(stderr, "[ff7] could not map ff7_en.exe in %s\n", game_dir);
        return 71;
    }
    /* The mods' hext patches: after the image is mapped, before FFNx (7th Heaven patches the
     * process before the driver loads). */
    const long long t_image = boot_ms();
    ff7_hext_apply_mods();
    const long long t_hext = boot_ms();
#ifdef FF7_WITH_FFNX
    /* FFNx's DllMain: version check on the mapped image, FFNx.toml, hooks. As AF3DN.P on
     * Windows it runs before WinMain, so here it runs before the entry. */
    if (ff7_ffnx_attach() != 0) {
        fprintf(stderr, "[ff7] FFNx refused this exe (see FFNx.log)\n");
        return 72;
    }
#endif
    fprintf(stderr, "[ff7] start: mods %lld ms, game image %lld ms, mod patches %lld ms, FFNx %lld ms\n",
            t_mods - t0, t_image - t_mods, t_hext - t_image, boot_ms() - t_hext);
    fprintf(stderr, "[ff7] calling lifted entry 0x%08X\n", recomp_host_entry());
    uint32_t rc = recomp_host_run();
    fprintf(stderr, "[ff7] entry returned 0x%08X\n", rc);
    return (int)rc;
}
