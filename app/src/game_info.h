#ifndef VCS_GAME_INFO_H
#define VCS_GAME_INFO_H

#include <stdint.h>
#include <time.h>

#define VCS_MAX_GAMES 256

typedef struct {
    char     title_id[16];
    char     title[128];
    char     save_path[256];
    char     icon_path[256];
    int      has_local_save;
    int      is_running;
    int      local_file_count;
    uint64_t local_size;
    time_t   local_mtime;
} VcsGameInfo;

/* Populate full metadata for a single TitleID */
void vcs_load_game_info(const char *title_id, VcsGameInfo *out);

/* Refresh local save size / mtime / running status */
void vcs_refresh_game_local_stats(VcsGameInfo *info);

/* Scan ux0:user/00/savedata/ for installed PSV saves, sorted newest-first */
int  vcs_scan_savedata_games(VcsGameInfo *list, int max_count);

/* Check if a specific TitleID is currently running/suspended in background */
int  vcs_is_title_running(const char *title_id);

#endif /* VCS_GAME_INFO_H */
