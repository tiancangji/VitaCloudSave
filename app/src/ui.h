#ifndef VCS_UI_H
#define VCS_UI_H

#include "config.h"
#include "game_info.h"
#include "pfs_save.h"
#include "webdav.h"

#include <vita2d.h>

typedef enum {
    VCS_SCREEN_GAME_LIST = 0,
    VCS_SCREEN_GAME_SYNC = 1
} VcsScreenMode;

typedef enum {
    VCS_MODAL_NONE = 0,
    VCS_MODAL_MENU,
    VCS_MODAL_CLOUD_HISTORY,
    VCS_MODAL_LOCAL_BACKUPS,
    VCS_MODAL_SETTINGS,
    VCS_MODAL_CONFIRM,
    VCS_MODAL_MESSAGE
} VcsModalType;

typedef enum {
    VCS_CONFIRM_NONE = 0,
    VCS_CONFIRM_UPLOAD,
    VCS_CONFIRM_DOWNLOAD_LATEST,
    VCS_CONFIRM_DOWNLOAD_HISTORY,
    VCS_CONFIRM_RESTORE_LOCAL_BACKUP,
    VCS_CONFIRM_EXIT
} VcsConfirmAction;

typedef struct {
    VcsConfig      cfg;
    VcsScreenMode  screen;
    int            direct_launch_mode; /* legacy launch.txt entry */
    int            enter_is_circle;    /* 1 on JP/CN Vita where O=Enter, X=Cancel */

    /* Game list (only used when launched from bubble directly) */
    VcsGameInfo    games[VCS_MAX_GAMES];
    int            game_overflow;
    int            game_count;
    int            game_sel;
    int            game_scroll;

    /* Current target game state */
    VcsGameInfo    cur_game;
    vita2d_texture *cur_icon;
    VcsRemoteInfo  remote_info;
    int            remote_checked;
    int            remote_ok;
    int            restore_status;
    int            verified;
    char           remote_err[256];

    VcsHistoryItem cloud_history[VCS_MAX_HISTORY_ITEMS];
    int            cloud_history_count;

    VcsLocalBackupItem local_backups[VCS_MAX_LOCAL_BACKUPS];
    int            local_backup_count;

    /* Main action selection: 0 = Upload, 1 = Download */
    int            action_sel;

    /* Modal state */
    VcsModalType     modal;
    int              modal_sel;
    VcsConfirmAction confirm_action;
    int              confirm_target_idx;
    char             modal_title[128];
    char             modal_body[512];
    int              modal_is_error;

    /* Main thread renders the progress mailbox */
    int            show_progress;
    float          progress_val;
    double         progress_speed_kbs;
    char           progress_title[128];
    char           progress_stage[160];

    /* Animation timer & re-entrancy guard */
    float          anim_time;
    int            is_loading;
    int            should_exit;
} VcsAppState;

int  vcs_ui_init(VcsAppState *st);
void vcs_ui_term(VcsAppState *st);
void vcs_ui_free_cur_icon(VcsAppState *st);
void vcs_ui_load_cur_icon(VcsAppState *st);
void vcs_ui_render(VcsAppState *st);
void vcs_ui_render_progress(VcsAppState *st, float pct, double speed_kbs, const char *stage);

/* Formatting helpers */
void vcs_fmt_size(uint64_t bytes, char *out, size_t cap);
void vcs_fmt_time(time_t t, char *out, size_t cap);

#endif /* VCS_UI_H */
