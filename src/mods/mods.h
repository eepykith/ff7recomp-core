/* mods.h - the 7th Heaven mod overlay (C API for the runtime's path mapper).
 *
 * A profile (written by the launcher) lists mods in priority order -- the first that
 * provides a file wins, as in 7th Heaven -- each an .iro archive or a folder, with its
 * option choices:
 *
 *   <Profile Language="en">
 *     <Mod Path="mods/IFRIT.iro"> <Option ID="SomeOption" Value="1"/> </Mod>
 *     <Mod Path="mods/NinostyleChibi"/>
 *     <Mod Path="mods/Other.iro" Enabled="false"/>     (kept in order, not applied)
 *   </Profile>
 *
 * Paths are relative to the profile's folder or absolute. Each mod's mod.xml decides which
 * of its folders are active (ModFolder / Conditional with ActiveWhen); the files in them
 * replace game files with the same path relative to one of the folders 7th Heaven watches:
 * data/ (and data/lang-<language>/ for the 2026 edition), FFNx's mods/Textures/, and the
 * game root (FFNx's direct/ and other root files).
 *
 * Archive entries are extracted on first use into the cache folder (reused while the
 * archive is unchanged), so every consumer -- the game's CreateFile, FFNx's fopen, FFmpeg --
 * opens an ordinary file.
 */
#ifndef FF7_MODS_H
#define FF7_MODS_H
#ifdef __cplusplus
extern "C" {
#endif

/* Load the profile (0 on success; a missing profile file = no mods, also 0). The report
 * (mods, active folders, unsupported parts) goes to stderr. */
int ff7_mods_load(const char *profile_path, const char *cache_dir);

/* `rel` is a path relative to the game root ('/' separators, any case). If an active mod
 * replaces it, write the host path of the replacement into buf and return buf; else NULL. */
const char *ff7_mods_redirect(const char *rel, char *buf, unsigned n);

/* 1: FFNx's post shaders (shaders/FFNx.post.*) stay ours whatever the mods replace: they draw
 * Sharpen and the CRT filter, which a mod's copy does not have (#132). 0 (default): as any file. */
void ff7_mods_keep_post_shaders(int on);

/* The mod cache's counted size in bytes while a size limit is set (<files>/modcache.txt
 * "limit_mb=N", issue #75), else 0. */
unsigned long long ff7_mods_cache_bytes(void);

/* Load the profile and report, as JSON (malloc'd; free it), the game files two enabled mods
 * both replace (the one earlier in the profile wins) and the mods' <Compatibility> Forbid /
 * Require entries: {"mods":[{file,id,name}], "overlaps":[{winner,loser,files,conditional,
 * areas:[{area,files}],examples}], "forbids":[{mod,other,why}], "requires":[{mod,id,why}]}. */
char *ff7_mods_conflicts_json(const char *profile_path);

/* Like ff7_mods_redirect, but the nth active mod's copy (0 = the winner, 1 = the one below, ...). */
const char *ff7_mods_redirect_nth(const char *rel, unsigned nth, char *buf, unsigned n);

/* A setting of FFNx.toml that an enabled mod asks for (mod.xml's <FFNxConfig>, which 7th Heaven
 * writes into it at launch): copied into buf and returned, or NULL if no mod sets it. The mod
 * highest in the list wins, as for files; a list's items are joined by ','. FFNx's read_cfg takes
 * the music ones. */
const char *ff7_mods_ffnx_config(const char *key, char *buf, unsigned n);

/* Number of game paths the loaded mods replace (0 = no mods). */
unsigned ff7_mods_count(void);

/* The enabled mods' hext patch files in the order 7th Heaven applies them (lowest-priority
 * mod first, so the highest-priority mod's bytes win): cb(mod, file, text, len, ctx). */
typedef void (*ff7_mods_hext_cb)(const char *mod, const char *file, const char *text, unsigned len, void *ctx);
void ff7_mods_hext(ff7_mods_hext_cb cb, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
