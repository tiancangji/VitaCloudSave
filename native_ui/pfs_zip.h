#ifndef VCS_PFS_ZIP_H
#define VCS_PFS_ZIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VCS_MAX_LOCAL_BACKUPS 16

typedef struct {
    char     filename[96];
    char     full_path[256];
    uint64_t size;
} VcsLocalBackupItem;

int vcs_restore_pending(const char *title_id);
int vcs_pfs_ensure_ready(char *err_buf, size_t err_cap);

int vcs_pfs_pack_save_to_zip(const char *title_id,
                             const char *dest_zip_path,
                             uint64_t *out_zip_size,
                             char out_sha256[65],
                             int *out_file_count,
                             char *err_buf,
                             size_t err_cap);

int vcs_pfs_restore_save_from_zip(const char *title_id,
                                  const char *src_zip_path,
                                  int make_local_backup,
                                  int *out_restored_files,
                                  char *err_buf,
                                  size_t err_cap);

int vcs_list_local_backups(const char *title_id,
                           VcsLocalBackupItem *out_items,
                           int max_items);

int vcs_is_game_running(const char *title_id);
int vcs_close_running_game(const char *title_id);

#ifdef __cplusplus
}
#endif

#endif /* VCS_PFS_ZIP_H */
