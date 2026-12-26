// FF7_IOS_BASED_MEMORY: guest addresses go through G2H (tools/based_memory_port.py)
extern "C" {
#include "recomp_types.h"
}
// savestate_ffnx.cpp - what the save states (src/host/ff7_savestate.c) need from FFNx: the
// game's mode, whether this moment can be saved, an on-screen note, and FFNx's texture sets.
//
// Texture sets live in guest memory (the game holds them) but carry host state: GPU texture
// handles, and gl_texture_set's std::maps whose nodes are host memory. A loaded state brings
// back the guest bytes of the sets alive when it was saved, with handles and map pointers
// from that moment (or another process). So: every set FFNx creates is registered here; the
// list is part of the state; before a load the current sets' GPU textures are deleted, and
// after it every saved set gets fresh maps and has each palette it had uploaded again from
// the image data in (restored) guest memory -- FFNx's own common_load_texture.
#include <cstdio>
#include <cstring>
#include <new>
#include <set>
#include <string>
#include <vector>
#include "common.h"
#include "globals.h"
#include "gl.h"
#include "log.h"
#include "renderer.h"
#include "ff7/defs.h"
#include "ff7/field/enter.h"
#include "ff7/widescreen.h"
#include "ff7/battle/camera.h"
#include <array>
#include "audio.h"
#include "music.h"
#include "ff7_savestate.h"
#include "ff7_text_utf8.h"
#include <algorithm>
#include <cstddef>

namespace ff7::battle { extern std::array<bool, 16> isNewCameraFunction; }   // ff7/battle/camera.cpp
void ff7r_field_fade_get(uint32_t *color, uint32_t *field_id);   // field.cpp
void ff7r_field_fade_set(uint32_t color, uint32_t field_id);

void stop_music_for_channel(int channel);   // music.cpp
extern bool next_music_channel;             // music.cpp: the channel ff7_play_midi plays on
bool no_loop(uint32_t midi);                // music.cpp
void ff7r_lgp_files_forget();               // ff7/file.cpp (FF7Recomp)
void ff7r_disk_files_each(void (*fn)(uint32_t block, const char *path, const char *mode, long pos, void *ctx), void *ctx);
void ff7r_disk_files_close_all();
bool ff7r_disk_file_reopen(uint32_t block, const char *path, const char *mode, long pos);
// gl/deferred.cpp: queues allocated once from the game heap, kept across frames
extern struct deferred_draw *deferred_draws;
extern uint32_t num_deferred;
extern struct deferred_sorted_draw *deferred_sorted_draws;
extern char *kernel2_sections[20];                          // ff7/kernel.cpp
extern uint32_t kernel2_section_counter;
extern uint32_t num_sorted_deferred;
extern "C" uint32_t universal_buttons_ss_count();          // ff7/universal_buttons.cpp
extern "C" void universal_buttons_ss_get(uint32_t *out);
extern "C" void universal_buttons_ss_set(const uint32_t *in);
namespace ff7::field {                                        // ff7/field/kawai_eyetx.cpp (FF7Recomp)
void ff7r_facial_owned_textures(void (*fn)(uint32_t va, void *ctx), void *ctx);
void ff7r_facial_forget();
void ff7r_facial_unload(uint32_t va);
}

namespace {
std::set<uint32_t> g_sets;                 // live texture sets (guest addresses)
std::vector<uint32_t> g_restored;          // the sets of a state being loaded
}

extern "C" void ffnx_ss_texture_set_created(uint32_t ts) { g_sets.insert(ts); }
extern "C" void ffnx_ss_texture_set_destroyed(uint32_t ts) { g_sets.erase(ts); }

namespace {

int ss_save(void *, ff7_ss_writer put, void *buf) {
    uint32_t n = (uint32_t)g_sets.size();
    if (put(buf, &n, 4)) return -1;
    for (uint32_t ts : g_sets) if (put(buf, &ts, 4)) return -1;
    return 0;
}

// The running game's sets are about to be replaced: free their GPU textures (their guest
// bytes are about to be overwritten, so read the handles now). Each texture once: with a
// texture mod, the palettes that have no image of their own share one (gl_set's
// default_texture_id, saveload.cpp), and destroying a bgfx handle twice frees whatever got it
// next.
void ss_before_load(void *) {
    ff7r_lgp_files_forget();            // still the running game's heap: its blocks can be read
    ffnx_ss_loads++;                    // guest_abi.h: blocks FFNx keeps in the game heap are gone
    std::set<uint32_t> gone;
    for (uint32_t a : g_sets) {
        struct ff7_texture_set *ts = (struct ff7_texture_set *)G2H(a);
        struct gl_texture_set *gl = ts->ogl.gl_set;
        uint32_t *handles = ts->texturehandle;
        if (!gl || !handles) continue;
        for (uint32_t i = 0; i < gl->textures; i++) gone.insert(handles[i]);
        gone.insert(gl->default_texture_id);
        for (auto &kv : gl->additional_textures) gone.insert(kv.second);
        for (auto &kv : gl->animated_textures) gone.insert(kv.second);
    }
    gone.erase(0);
    for (uint32_t t : gone) newRenderer.deleteTexture(t);
    g_sets.clear();
}

void ss_restore(void *, const void *data, size_t n) {
    g_restored.clear();
    if (n < 4) return;
    uint32_t count;
    std::memcpy(&count, data, 4);
    if (n < 4 + 4ull * count) return;
    g_restored.resize(count);
    std::memcpy(g_restored.data(), (const uint8_t *)data + 4, 4ull * count);
}

void ss_after_load(void *) {
    ffnx_ss_loads++;                    // and whatever was made again before the heap was replaced
    int sets = 0, uploads = 0;
    for (uint32_t a : g_restored) {
        struct ff7_texture_set *ts = (struct ff7_texture_set *)G2H(a);
        struct gl_texture_set *gl = ts->ogl.gl_set;
        g_sets.insert(a);
        if (!gl) continue;
        // the maps' bytes are another moment's host pointers: start them afresh (leaking
        // whatever they pointed at, which belongs to that moment)
        new (&gl->animated_textures) std::map<std::string, uint32_t>();
        new (&gl->additional_textures) std::map<uint16_t, uint32_t>();
        for (short slot = RendererTextureSlot::TEX_NML; slot < RendererTextureSlot::COUNT; slot++) gl->additional_textures[slot] = 0;
        // the shared stand-in for palettes a texture mod has no image for: freed above (or
        // another process's), so the uploads below must make a new one, not hand this back
        gl->default_texture_id = 0;
        uint32_t *handles = ts->texturehandle;
        struct tex_header *generic = ts->tex_header;
        if (!handles || !generic) continue;
        struct ff7_tex_header *th = (struct ff7_tex_header *)generic;
        const uint32_t keep = th->palette_index;
        std::vector<uint32_t> had;
        for (uint32_t i = 0; i < gl->textures; i++) if (handles[i]) { had.push_back(i); handles[i] = 0; }
        // a mod's image, at the mod's size: the upload below sets this again when the mod is here.
        // Without it (the mod was turned off since) that size would be read from the game's own,
        // smaller image.
        if (!had.empty()) ts->ogl.external = 0;
        for (uint32_t i : had) {
            th->palette_index = i;
            common_load_texture((struct texture_set *)ts, generic, ts->texture_format);
            uploads++;
        }
        th->palette_index = keep;
        sets++;
    }
    g_restored.clear();
    ffnx_info("savestate: %d texture sets rebuilt (%d uploads)\n", sets, uploads);
}

const ff7_savestate_hook g_hook = { "ffnx-textures", nullptr, ss_save, ss_before_load, ss_restore, ss_after_load };

// ---- facial textures (ff7/field/kawai_eyetx.cpp): expression eyes and mouths a mod ships ----
// FFNx loads them through the game and keeps the pointers in a host cache, which it unloads at
// the next field change. After a load those pointers name memory of another moment: unloading
// them freed garbage (GitHub #68: a crash at the next area change; #74: a crash right at the
// load, when it changes the field). The state carries the cache's textures; a load forgets
// the running session's (their memory is gone) and unloads the saved session's, which only
// that cache held. Registered before the scene hook: its KAWAI reset may clear the cache.
std::vector<uint32_t> g_facial;
bool g_facial_have;
int facial_save(void *, ff7_ss_writer put, void *buf) {
    std::vector<uint32_t> v;
    ff7::field::ff7r_facial_owned_textures([](uint32_t va, void *ctx) { static_cast<std::vector<uint32_t> *>(ctx)->push_back(va); }, &v);
    const uint32_t n = (uint32_t)v.size();
    if (put(buf, &n, 4)) return -1;
    return v.empty() ? 0 : put(buf, v.data(), v.size() * 4);
}
void facial_restore(void *, const void *data, size_t n) {
    g_facial.clear();
    uint32_t count = 0;
    if (n >= 4) std::memcpy(&count, data, 4);
    g_facial_have = n >= 4 && n == 4 + 4ull * count;
    if (g_facial_have && count) {
        g_facial.resize(count);
        std::memcpy(g_facial.data(), (const uint8_t *)data + 4, 4ull * count);
    }
}
void facial_after_load(void *) {
    ff7::field::ff7r_facial_forget();
    // a state from before this record: its session's textures stay allocated (a few KB)
    for (uint32_t va : g_facial) ff7::field::ff7r_facial_unload(va);
    if (!g_facial.empty()) ffnx_info("savestate: %u facial textures of the saved moment unloaded\n", (unsigned)g_facial.size());
    g_facial.clear();
    g_facial_have = false;
}
const ff7_savestate_hook g_facial_hook = { "ffnx-facial", nullptr, facial_save, nullptr, facial_restore, facial_after_load };

// ---- the scene around the state: music, and FFNx's per-field host state ------------------
// FFNx sets these up when a scene is entered (the game's own calls), which a load skips: the
// music the state had, and the field caches and widescreen layout FFNx derives from the field.
// Channel 1 is where FFNx plays battle music (external_music_resume), with the area's track
// paused aside, to go on after the battle. The tracks' names say which file a music pack chose
// (bat_<battle>, field_<name>): FFNx picks by the running game's mode, which is another one
// during a load. A game paused by the player holds its music: those channels are not playing, but
// have their track's number and name, and their bit in `held`. Fields are appended: states from
// before have only the first three, or five.
struct SceneState {
    uint32_t music_id; uint32_t music_playing; int32_t mode;
    uint32_t music1_id; uint32_t music1_playing;
    uint32_t paused_id; uint32_t paused;
    char name[2][64]; char paused_name[64];
    uint32_t fade_color, fade_field;   // the field's black overlay (field.cpp)
    uint32_t held;                     // bit c: channel c's track is held, until the player goes on
};
SceneState g_scene_loaded;
bool g_scene_have, g_scene_have_ch1, g_scene_have_names;

// Is the channel playing this track (this file)?
bool music_is(int channel, uint32_t id, const char *name) {
    return nxAudioEngine.isMusicPlaying(channel) && nxAudioEngine.currentMusicId(channel) == id
        && nxAudioEngine.ff7rMusicName(channel) == name;
}
bool music_waits(uint32_t id, const char *name) {
    uint32_t top; std::string top_name;
    return nxAudioEngine.ff7rPausedMusic(&top, &top_name) && top == id && top_name == name;
}
bool music_start(int channel, uint32_t id, const char *name, double fade = 0.0) {
    if (!name[0]) return false;
    NxAudioEngine::MusicOptions options;
    options.matchName = true;
    options.fadetime = fade;
    if (!nxAudioEngine.playMusic(name, id, channel, options)) return false;
    nxAudioEngine.setMusicLooping(!no_loop(id), channel);
    return true;
}
// The area's track the state has paused behind its battle: pause it if it plays now, else start
// it unheard. FFNx takes it up again when the game asks for it after the battle.
void music_wait(const SceneState &s) {
    if (music_waits(s.paused_id, s.paused_name)) return;
    nxAudioEngine.ff7rForgetPausedMusic();
    if (music_is(0, s.paused_id, s.paused_name)) {
        nxAudioEngine.pauseMusic(0, 0.2, true);
    } else {
        const bool keep0 = s.music_playing && music_is(0, s.music_id, s.name[0]);
        const bool keep1 = s.music1_playing && music_is(1, s.music1_id, s.name[1]);
        const int channel = !keep0 ? 0 : !keep1 ? 1 : -1;
        if (channel < 0 || !music_start(channel, s.paused_id, s.paused_name, 0.001)) return;
        nxAudioEngine.pauseMusic(channel, 0.0, true);
    }
    ffnx_info("savestate: music %u (%s) waits for the battle's end\n", s.paused_id, s.paused_name);
}

// The track the state's paused game holds on this channel: there and paused, so it is heard again
// when the player goes on.
void music_hold(int channel, uint32_t id, const char *name, bool battle) {
    const bool there = nxAudioEngine.ff7rMusicHeld(channel) && nxAudioEngine.ff7rMusicId(channel) == id
        && nxAudioEngine.ff7rMusicName(channel) == name;
    if (there) return;
    if (!music_is(channel, id, name) && !music_start(channel, id, name, 0.001)) {
        next_music_channel = channel == 1;
        next_music_is_battle = battle;
        ff7_play_midi(id);
        next_music_is_battle = false;
        next_music_channel = 0;
    }
    nxAudioEngine.pauseMusic(channel, 0.0);
    ffnx_info("savestate: music ch%d %u (%s) held, the game is paused\n", channel, id, name);
}

int scene_save(void *, ff7_ss_writer put, void *buf) {
    SceneState s{ nxAudioEngine.currentMusicId(0), nxAudioEngine.isMusicPlaying(0) ? 1u : 0u, ff7_ss_driver_mode(),
                  nxAudioEngine.currentMusicId(1), nxAudioEngine.isMusicPlaying(1) ? 1u : 0u };
    for (int c = 0; c < 2; c++)
        if (nxAudioEngine.isMusicPlaying(c)) std::snprintf(s.name[c], sizeof s.name[c], "%s", nxAudioEngine.ff7rMusicName(c).c_str());
    for (int c = 0; c < 2; c++) {
        if (!nxAudioEngine.ff7rMusicHeld(c)) continue;
        s.held |= 1u << c;
        (c ? s.music1_id : s.music_id) = nxAudioEngine.ff7rMusicId(c);
        std::snprintf(s.name[c], sizeof s.name[c], "%s", nxAudioEngine.ff7rMusicName(c).c_str());
    }
    std::string paused;
    if (nxAudioEngine.ff7rPausedMusic(&s.paused_id, &paused)) {
        s.paused = 1;
        std::snprintf(s.paused_name, sizeof s.paused_name, "%s", paused.c_str());
    }
    ff7r_field_fade_get(&s.fade_color, &s.fade_field);
    return put(buf, &s, sizeof s);
}
void scene_restore(void *, const void *data, size_t n) {
    g_scene_have = n >= offsetof(SceneState, music1_id);
    g_scene_have_ch1 = n >= offsetof(SceneState, paused_id);
    g_scene_have_names = n >= offsetof(SceneState, fade_color);
    g_scene_loaded = SceneState{};
    if (g_scene_have) std::memcpy(&g_scene_loaded, data, std::min(n, sizeof g_scene_loaded));
    for (char *name : { g_scene_loaded.name[0], g_scene_loaded.name[1], g_scene_loaded.paused_name }) name[63] = 0;
}
void scene_after_load(void *) {
    // the mode the state was saved in: FFNx's cached mode only catches up next frame
    const int mode = g_scene_have ? g_scene_loaded.mode : ff7_ss_driver_mode();
    if (g_scene_have) {
        const SceneState &s = g_scene_loaded;
        // with names, the same track is the same file; without, the same number
        auto plays = [&](int channel, uint32_t id) {
            return g_scene_have_names && s.name[channel][0] ? music_is(channel, id, s.name[channel])
                : nxAudioEngine.isMusicPlaying(channel) && nxAudioEngine.currentMusicId(channel) == id;
        };
        if (g_scene_have_names && s.paused) music_wait(s);
        // a track the running game holds and the state doesn't: not to be heard when the state is unpaused
        for (int c = 0; c < 2; c++)
            if (g_scene_have_ch1 && !(s.held >> c & 1) && !(c ? s.music1_playing : s.music_playing)
                && nxAudioEngine.ff7rMusicHeld(c)) nxAudioEngine.stopMusic(c, 0.0);
        const uint32_t was = nxAudioEngine.currentMusicId(0);
        if (s.held & 1) {
            music_hold(0, s.music_id, s.name[0], false);
        } else if (s.music_playing && !plays(0, s.music_id)) {
            if (!music_start(0, s.music_id, s.name[0])) ff7_play_midi(s.music_id);
            ffnx_info("savestate: music %u -> %u\n", was, s.music_id);
        } else if (!s.music_playing && nxAudioEngine.isMusicPlaying(0)) {
            stop_music_for_channel(0);
            ffnx_info("savestate: music %u stopped\n", was);
        }
        if (g_scene_have_ch1) {
            const uint32_t was1 = nxAudioEngine.currentMusicId(1);
            if (s.held & 2) {
                music_hold(1, s.music1_id, s.name[1], mode == MODE_BATTLE);
            } else if (s.music1_playing && !plays(1, s.music1_id)) {
                if (!music_start(1, s.music1_id, s.name[1])) {
                    // as the game starts it: on channel 1, and in a battle as battle music
                    next_music_channel = 1;
                    next_music_is_battle = mode == MODE_BATTLE;
                    ff7_play_midi(s.music1_id);
                    next_music_is_battle = false;
                    next_music_channel = 0;
                }
                ffnx_info("savestate: music ch1 %u -> %u\n", was1, s.music1_id);
            } else if (!s.music1_playing && nxAudioEngine.isMusicPlaying(1)) {
                stop_music_for_channel(1);
                ffnx_info("savestate: music ch1 %u stopped\n", was1);
            }
        }
        // a track the running game had paused behind its own battle is not this state's
        if (g_scene_have_names && !(s.paused && music_waits(s.paused_id, s.paused_name))) nxAudioEngine.ff7rForgetPausedMusic();
        ff7r_field_fade_set(s.fade_color, s.fade_field);   // none in an older state
        g_scene_have = false;
    }
    if (mode == MODE_FIELD) {          // ff7/field/enter.h, without the game's part
        using namespace ff7::field;
        ff7_handle_KAWAI_reset();
        field_3d_world_pos = {INVALID_VALUE, INVALID_VALUE};
        bg_main_layer_pos = {INVALID_VALUE, INVALID_VALUE};
        bg_layer3_pos = {INVALID_VALUE, INVALID_VALUE};
        bg_layer4_pos = {INVALID_VALUE, INVALID_VALUE};
        field_curr_delta_world_pos = {INVALID_VALUE, INVALID_VALUE};
        cursor_position = {INVALID_VALUE, INVALID_VALUE};
        for (auto &external_data : external_model_data) {
            external_data.moveFrameIndex = 0;
            external_data.rotationMoveFrameIndex = 0;
            external_data.prevCollisionRadius = 0;
        }
        ff7_field_reset_blink_frames();
        if (widescreen_enabled || enable_uncrop) widescreen.initParamsFromConfig();
    }
}
const ff7_savestate_hook g_scene_hook = { "ffnx-scene", nullptr, scene_save, nullptr, scene_restore, scene_after_load };

// ---- button prompts: which game objects FFNx swapped the controller-button atlas into ------
// (ff7/universal_buttons.cpp). Registered after the texture sets: their rebuild comes first.
std::vector<uint32_t> g_prompts;
bool g_prompts_have;
int prompts_save(void *, ff7_ss_writer put, void *buf) {
    std::vector<uint32_t> v(3 * universal_buttons_ss_count());
    universal_buttons_ss_get(v.data());
    return put(buf, v.data(), v.size() * 4);
}
void prompts_restore(void *, const void *data, size_t n) {
    g_prompts.assign(3 * universal_buttons_ss_count(), 0);
    g_prompts_have = n == g_prompts.size() * 4;
    if (g_prompts_have) std::memcpy(g_prompts.data(), data, n);
}
void prompts_after_load(void *) {
    universal_buttons_ss_set(g_prompts_have ? g_prompts.data() : nullptr);
    g_prompts_have = false;
}
const ff7_savestate_hook g_prompts_hook = { "ffnx-prompts", nullptr, prompts_save, nullptr, prompts_restore, prompts_after_load };

// ---- FFNx's draw queues (gl/deferred.cpp): arrays allocated once from the game heap and kept
// across frames (magic effects use them). The state's heap has the arrays its own session had:
// point at those; a state without the record gets new ones (the old pointers would name memory
// the restored heap gives to something else).
uint32_t g_deferred[2];
bool g_deferred_have;
int deferred_save(void *, ff7_ss_writer put, void *buf) {
    uint32_t v[2] = { guest::to_va(deferred_draws), guest::to_va(deferred_sorted_draws) };
    return put(buf, v, sizeof v);
}
void deferred_restore(void *, const void *data, size_t n) {
    g_deferred_have = n == sizeof g_deferred;
    if (g_deferred_have) std::memcpy(g_deferred, data, n);
}
void deferred_after_load(void *) {
    deferred_draws = g_deferred_have ? guest::ptr_of<struct deferred_draw>(g_deferred[0]) : nullptr;
    deferred_sorted_draws = g_deferred_have ? guest::ptr_of<struct deferred_sorted_draw>(g_deferred[1]) : nullptr;
    num_deferred = 0;
    num_sorted_deferred = 0;
    g_deferred_have = false;
}
const ff7_savestate_hook g_deferred_hook = { "ffnx-deferred", nullptr, deferred_save, nullptr, deferred_restore, deferred_after_load };

// ---- the kernel texts (ff7/kernel.cpp): FFNx keeps pointers to the sections it read from
// kernel2.bin into the game heap. Where they are depends on what was allocated before them.
int kernel2_save(void *, ff7_ss_writer put, void *buf) {
    uint32_t v[21] = { kernel2_section_counter };
    for (int i = 0; i < 20; i++) v[1 + i] = (uint32_t)(uintptr_t)kernel2_sections[i];
    return put(buf, v, sizeof v);
}
void kernel2_restore(void *, const void *data, size_t n) {
    uint32_t v[21];
    if (n != sizeof v) return;
    std::memcpy(v, data, sizeof v);
    if (v[0] > 20) return;
    kernel2_section_counter = v[0];
    for (int i = 0; i < 20; i++) kernel2_sections[i] = (char *)G2H(v[1 + i]);
}
const ff7_savestate_hook g_kernel2_hook = { "ffnx-kernel2", nullptr, kernel2_save, nullptr, kernel2_restore, nullptr };

// ---- files open on disk (ff7/file.cpp, GitHub #91) ----
// A file the game opens outside the LGPs (audio.dat, for the sounds it loads itself) keeps a
// host FILE* in a game-heap block. A state from another launch brings back that launch's
// pointer, and the next read crashed in fseek. The state names each open file (block, mode,
// position, path); a load closes the running game's files and opens the state's again.
struct DiskFile { uint32_t block; std::string path, mode; long pos; };
std::vector<DiskFile> g_files_restored;
bool g_files_record = false;

int files_save(void *, ff7_ss_writer put, void *buf) {
    std::vector<uint8_t> out(4, 0);   // a version word, then the files
    out[0] = 1;
    ff7r_disk_files_each([](uint32_t block, const char *path, const char *mode, long pos, void *ctx) {
        auto &o = *(std::vector<uint8_t> *)ctx;
        uint32_t v[4] = { block, (uint32_t)pos, (uint32_t)std::strlen(mode), (uint32_t)std::strlen(path) };
        o.insert(o.end(), (const uint8_t *)v, (const uint8_t *)(v + 4));
        o.insert(o.end(), mode, mode + v[2]);
        o.insert(o.end(), path, path + v[3]);
    }, &out);
    return put(buf, out.data(), out.size());
}
void files_before_load(void *) {
    ff7r_disk_files_close_all();        // still the running game's heap
    g_files_restored.clear();
    g_files_record = false;
}
void files_restore(void *, const void *data, size_t n) {
    if (n < 4 || ((const uint8_t *)data)[0] != 1) return;
    g_files_record = true;
    const uint8_t *p = (const uint8_t *)data + 4, *end = (const uint8_t *)data + n;
    while (end - p >= 16) {
        uint32_t v[4];
        std::memcpy(v, p, 16); p += 16;
        if (v[2] > 8 || v[3] > 1024 || (size_t)(end - p) < (size_t)v[2] + v[3]) break;
        DiskFile f{ v[0], std::string((const char *)p + v[2], v[3]), std::string((const char *)p, v[2]), (long)v[1] };
        p += v[2] + v[3];
        g_files_restored.push_back(std::move(f));
    }
}
void files_after_load(void *) {
    if (!g_files_record) {
        // A state made before 1.1.60 has no list. The one file FF7 1.02 keeps open all game is
        // audio.dat: sub_00746DC3 seeks the handle at 0xDE644C before loading a sound.
        struct ff7_file *f = *(gptr<struct ff7_file> *)G2H(0xDE644Cu);
        if (f && f->name && f->fd && !f->context.use_lgp)
            g_files_restored.push_back({ (uint32_t)(uintptr_t)(struct lgp_file *)f->fd, std::string(f->name), "rb", 0 });
    }
    int ok = 0, failed = 0;
    for (const DiskFile &f : g_files_restored) {
        if (ff7r_disk_file_reopen(f.block, f.path.c_str(), f.mode.c_str(), f.pos)) ok++;
        else { failed++; ffnx_error("savestate: could not open %s again\n", f.path.c_str()); }
    }
    if (ok || failed) ffnx_info("savestate: %d open file(s) opened again%s\n", ok, g_files_record ? "" : " (older state)");
    g_files_restored.clear();
    g_files_record = false;
}
const ff7_savestate_hook g_files_hook = { "ffnx-files", nullptr, files_save, files_before_load, files_restore, files_after_load };

// ---- the battle camera (ff7/battle/camera.cpp) ----
// FFNx's free camera notes the formation's own view when a battle starts (setupInitialCamera), in
// host memory, and puts the camera there each idle frame. A state loaded into a session that never
// started that battle had zeros there: the camera stood on the arena's floor, at the enemies' feet.
// The view is in the state's own formation camera (guest memory), so it is noted again from there;
// that needs nothing from the record, so older states get it too.
int camera_save(void *, ff7_ss_writer put, void *buf) {
    uint8_t v[16];
    for (int i = 0; i < 16; i++) v[i] = ff7::battle::isNewCameraFunction[i];
    return put(buf, v, sizeof v);
}
void camera_before_load(void *) { ff7::battle::isNewCameraFunction.fill(false); }
void camera_restore(void *, const void *data, size_t n) {
    for (size_t i = 0; i < 16 && i < n; i++) ff7::battle::isNewCameraFunction[i] = ((const uint8_t *)data)[i] != 0;
}
void camera_after_load(void *) {
    ff7::battle::camera.reset();
    struct game_mode *m = getmode();   // the state's mode: the cached one is still the running game's
    if (m && m->driver_mode == MODE_BATTLE) ff7::battle::camera.setupInitialCamera();
}
const ff7_savestate_hook g_camera_hook = { "ffnx-battle-camera", nullptr, camera_save, camera_before_load, camera_restore, camera_after_load };

struct Register {
    Register() { ff7_savestate_register(&g_hook); ff7_savestate_register(&g_facial_hook); ff7_savestate_register(&g_scene_hook); ff7_savestate_register(&g_prompts_hook);
                 ff7_savestate_register(&g_deferred_hook); ff7_savestate_register(&g_kernel2_hook); ff7_savestate_register(&g_files_hook);
                 ff7_savestate_register(&g_camera_hook); }
} g_register;

}  // namespace


extern "C" int ff7_ss_driver_mode(void) {
    struct game_mode *m = getmode_cached();
    return m ? (int)m->driver_mode : -1;
}

extern "C" int ff7_ss_can_save(const char **why) {
    if (ff7_externals.movie_object && ff7_externals.movie_object->is_playing) { *why = "a movie is playing"; return 0; }
    switch (ff7_ss_driver_mode()) {
    case MODE_FIELD: case MODE_WORLDMAP: case MODE_BATTLE: case MODE_MENU: case MODE_MAIN_MENU:
        return 1;
    default:
        *why = "the game is between scenes";
        return 0;
    }
}

// The title screen and the opening credits run before the game has set up what a game in
// progress has (the game object's field and battle parts): a state saved in a game, loaded
// there, crashed straight away (#21, a fault in 0x00676578's callers). It is refused there;
// quickboot's "resume" first starts the game (Continue or New Game), then loads it.
extern "C" int ff7_ss_can_load(int saved_mode, const char **why) {
    const int now = ff7_ss_driver_mode();
    if ((now == MODE_MAIN_MENU || now == MODE_CREDITS) && saved_mode != now) {
        *why = "the title screen is up: start or continue a game first, then load the state";
        return 0;
    }
    return 1;
}

// Where the game is, for slot lists: the place name the main menu shows. The field script sets
// it (opcode MPNAM, 0x633691 in 1.02 US) in the savemap at +0xF0C: up to 24 characters of FF7
// text (ASCII shifted down by 0x20, 0xFF ends it; MPNAM has already expanded names and
// control codes). Outside fields the mode is named; with no place name yet, the field's own
// name. And the game's play-time counter.
extern "C" void ff7_ss_location(char *out, unsigned n, uint32_t *play_seconds) {
    struct savemap *sm = ff7_externals.savemap;
    *play_seconds = sm ? sm->seconds : 0;
    if (!n) return;
    out[0] = 0;
    char loc[80] = "";
    if (sm) {
        // UTF-8, accented letters kept (#111); whole characters only, so a short out never
        // ends in half of one
        std::string u = ff7text::to_utf8((const char *)sm + 0xF0C, 24, false);
        while (!u.empty() && u.back() == ' ') u.pop_back();
        size_t cap = std::min(sizeof loc - 1, n > 12 ? (size_t)n - 12 : (size_t)0);   // room for "Battle - "
        size_t k = std::min(u.size(), cap);
        while (k && k < u.size() && ((unsigned char)u[k] & 0xC0) == 0x80) k--;
        std::memcpy(loc, u.data(), k);
        loc[k] = 0;
    }
    switch (ff7_ss_driver_mode()) {
    case MODE_BATTLE: std::snprintf(out, n, "Battle%s%s", loc[0] ? " - " : "", loc); return;
    case MODE_WORLDMAP: std::snprintf(out, n, "World map"); return;
    case MODE_MENU: case MODE_MAIN_MENU: std::snprintf(out, n, "Menu%s%s", loc[0] ? " - " : "", loc); return;
    default: break;
    }
    if (loc[0]) std::snprintf(out, n, "%s", loc);
    else if (const char *f = get_current_field_name()) std::snprintf(out, n, "%s", f);
}

// The settings whose FFNx patches a state depends on: "120 FPS (x8 battles), 16:9".
extern "C" void ff7_ss_config(char *out, unsigned n) {
    static const char *const fps[] = { "original", "original", "30 FPS", "60 FPS", "120 FPS" };
    const char *ar = aspect_ratio == 0 ? "4:3" : aspect_ratio == 2 ? "16:9" : aspect_ratio == 3 ? "16:10" : "other aspect";
    std::snprintf(out, n, "%s (x%d battles), %s%s", ff7_fps_limiter >= 0 && ff7_fps_limiter <= 4 ? fps[ff7_fps_limiter] : "?",
                  battle_frame_multiplier, ar, (widescreen_enabled || enable_uncrop) ? " widescreen" : "");
}

extern "C" void ff7_ss_notify(const char *msg) {
    ffnx_info("savestate: %s\n", msg);
    show_popup_msg(TEXTCOLOR_LIGHT_BLUE, "%s", msg);
}
