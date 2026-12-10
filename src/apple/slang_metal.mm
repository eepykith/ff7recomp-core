// slang_metal.mm - RetroArch shader presets (.slangp) on Apple's Metal renderer, through
// librashader's Metal runtime (GitHub #114, Android 2.0.18's src/ffnx_port/slang.cpp).
//
// The app (Settings > Display > RetroArch shader) writes ../slang/settings.txt beside the game
// folder, as Android's launcher does:
//   preset=<absolute path of a .slangp>
//   param <name>=<value>          (any number: the preset's parameters the player changed)
// librashader is linked in statically (tools/apple/build_librashader.sh).
//
// Each frame FFNx's renderer (renderFrame, tools/ffnx_edit_android.py) sets ff7_slang_texture to
// the game's frame and touches the view ff7_slang_view after the post pass. bgfx's Metal
// renderer (patches/bgfx/0007) ends its encoder there and calls record() with the command
// buffer, the frame and the screen's texture: the preset's passes draw the frame into the
// picture's rectangle (ff7_slang_rect, fractions of the screen). If anything fails the reason
// goes to the log and to ../slang/status.txt (the app shows it), and the game goes back to its
// own post pass.
#import <Metal/Metal.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#define LIBRA_RUNTIME_METAL
#include "librashader.h"

extern "C" {
struct Ff7SlangFrameMtl {   // patches/bgfx/0007-metal-slang-preset-hook.patch
    void *commandQueue;
    void *commandBuffer;
    void *src;
    uint32_t srcWidth, srcHeight;
    void *dst;
    uint32_t dstWidth, dstHeight;
};
extern int (*ff7_slang_record_mtl)(const Ff7SlangFrameMtl *);
extern uint16_t ff7_slang_view;
extern uint16_t ff7_slang_texture;
float ff7_slang_rect[4] = {0.0f, 0.0f, 1.0f, 1.0f};   // x, y, width, height: fractions of the screen
}

namespace {
std::string g_preset;
std::vector<std::pair<std::string, float>> g_params;
libra_shader_preset_t g_loaded = nullptr;
libra_mtl_filter_chain_t g_chain = nullptr;
void *g_queue = nullptr;   // the queue the chain was built for
size_t g_frame = 0;
bool g_failed = false;

void status(const char *what, const std::string &detail) {
    fprintf(stderr, "[slang] %s%s%s\n", what, detail.empty() ? "" : ": ", detail.c_str());
    if (FILE *f = fopen("../slang/status.txt", "wb")) {
        fprintf(f, "%s\n%s\n%s\n", what, g_preset.c_str(), detail.c_str());
        fclose(f);
    }
}

std::string message(libra_error_t err) {
    std::string s = "unknown error";
    char *text = nullptr;
    if (libra_error_write(err, &text) == 0 && text) {
        s = text;
        libra_error_free_string(&text);
    }
    libra_error_free(&err);
    return s;
}

bool fail(const char *what, libra_error_t err) {
    status(what, message(err));
    g_failed = true;
    return false;
}

bool load_preset() {   // g_loaded from settings.txt's preset and parameters
    if (libra_error_t e = libra_preset_create(g_preset.c_str(), &g_loaded)) {
        g_loaded = nullptr;
        return fail("the preset did not load", e);
    }
    for (auto &p : g_params)
        if (libra_error_t e = libra_preset_set_param(&g_loaded, p.first.c_str(), p.second))
            fprintf(stderr, "[slang] parameter %s: %s\n", p.first.c_str(), message(e).c_str());
    return true;
}

int record(const Ff7SlangFrameMtl *f) {
    if (g_failed) return 0;
    @autoreleasepool {
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)f->commandQueue;
        id<MTLCommandBuffer> cmd = (__bridge id<MTLCommandBuffer>)f->commandBuffer;
        id<MTLTexture> src = (__bridge id<MTLTexture>)f->src;
        id<MTLTexture> dst = (__bridge id<MTLTexture>)f->dst;

        if (g_chain && f->commandQueue != g_queue) {   // a new device: the old chain went with it
            g_chain = nullptr;
            status("off", "the Metal device changed");
            g_failed = true;
            return 0;
        }
        if (!g_chain) {
            if (!g_loaded && !load_preset()) return 0;
            filter_chain_mtl_opt_t opt = {};
            opt.version = LIBRASHADER_CURRENT_VERSION;
            opt.force_no_mipmaps = false;
            if (libra_error_t e = libra_mtl_filter_chain_create_deferred(&g_loaded, queue, cmd, &opt, &g_chain)) {
                g_loaded = nullptr;
                g_chain = nullptr;
                return fail("the preset's shaders did not build", e);
            }
            g_loaded = nullptr;   // the chain owns the preset now
            g_queue = f->commandQueue;
            g_frame = 0;
            status("on", "");
        }

        libra_viewport_t vp;
        vp.x = ff7_slang_rect[0] * f->dstWidth;
        vp.y = ff7_slang_rect[1] * f->dstHeight;
        vp.width = (uint32_t)(ff7_slang_rect[2] * f->dstWidth + 0.5f);
        vp.height = (uint32_t)(ff7_slang_rect[3] * f->dstHeight + 0.5f);
        if (vp.width == 0 || vp.height == 0) return 0;
        frame_mtl_opt_t fo = {};
        fo.version = LIBRASHADER_CURRENT_VERSION;
        fo.frame_direction = 1;
        fo.total_subframes = 1;
        fo.current_subframe = 1;
        fo.frames_per_second = 60.0f;
        if (libra_error_t e = libra_mtl_filter_chain_frame(&g_chain, cmd, g_frame++, src, dst, &vp, nullptr, &fo))
            return fail("a frame failed", e);
    }
    return 1;
}
}  // namespace

// The renderer asks each frame: draw through the preset? (false once it failed)
extern "C" int ff7_slang_active(void) { return ff7_slang_record_mtl != nullptr && !g_failed; }

void slang_init() {
    FILE *f = fopen("../slang/settings.txt", "rb");
    if (!f) return;
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "preset=", 7)) g_preset = line + 7;
        else if (!strncmp(line, "param ", 6)) {
            if (char *eq = strchr(line + 6, '=')) {
                *eq = 0;
                g_params.emplace_back(line + 6, (float)atof(eq + 1));
            }
        }
    }
    fclose(f);
    if (g_preset.empty()) return;
    if (!load_preset()) return;
    fprintf(stderr, "[slang] preset %s, %zu parameters changed\n", g_preset.c_str(), g_params.size());
    ff7_slang_record_mtl = record;
}
