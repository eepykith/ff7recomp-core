#pragma once
/* Mod Trimmer (src/mods/mod_trim.cpp): remove the files of a mod that its chosen options never
 * use. Launcher only. */
#ifdef __cplusplus
extern "C" {
#endif
char *ff7_mod_trim(const char *path, const char *const *ids, const int *values, int n,
                   const char *mods_dir, int run);
void ff7_mod_trim_progress(unsigned long long *done, unsigned long long *total);
void ff7_mod_trim_cancel(void);
#ifdef __cplusplus
}
#endif
