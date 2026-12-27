/* UTF-8 at the C! boundary, UTF-16 at the Windows boundary. */
#ifndef CB_WINFS_H
#define CB_WINFS_H
#include <stdio.h>
#include <stdint.h>
#include <wchar.h>

/* The caller frees these. A path is absolute, with / in UTF-8 and the
 * extended length prefix and backslashes in UTF-16. NULL on error. */
wchar_t *cb_wide(const char *utf8);
char *cb_utf8(const wchar_t *wide);
wchar_t *cb_wpath(const char *path);
char *cb_abspath(const char *path);

FILE *cb_fopen(const char *path, const char *mode);
int cb_mkdir(const char *path);
int cb_unlink(const char *path);
int cb_rename(const char *from, const char *to);
int cb_isdir(const char *path);

typedef struct CbDir CbDir;
CbDir *cb_opendir(const char *path);
const char *cb_readdir(CbDir *d);       /* valid until next read or close */
void cb_closedir(CbDir *d);
int cb_dir_isdir(CbDir *d);             /* properties of last name read */
int cb_dir_islink(CbDir *d);
int64_t cb_dir_size(CbDir *d);

/* Only for a standalone program, before its threads start. */
int cb_win_data(const char *app);
const char *cb_win_appdir(void);

/* The floor never follows a link below the root it was given. Paths here
 * are "data/...", "changeable/..." or "binary/assets/...". */
int cb_game_open(const char *root, const char *rel, int64_t *size);
int cb_game_space(const char *root, int64_t *size);
int cb_game_lock(const char *root, const char *rel);
int cb_game_put(const char *root, const char *rel, const void *data, size_t n);
int cb_game_remove(const char *root, const char *rel);
CbDir *cb_game_dir(const char *root, const char *rel);
int cb_disk_open(const char *path, int64_t *size);
#endif
