#ifndef VCS_PFS_SAVE_H
#define VCS_PFS_SAVE_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define VCS_MAX_LOCAL_BACKUPS 16

typedef struct {
    char     filename[128];
    char     full_path[320];
    uint64_t size;
    time_t   mtime;
} VcsLocalBackupItem;

/* Initialize bundled vcs_pfs_kernel.skprx + vcs_pfs_user.suprx. Returns 0 on success. */
int vcs_restore_pending(const char *title_id);
int  vcs_pfs_init(char *err_buf, size_t err_cap);
int  vcs_pfs_is_ready(void);

/* Compute SHA-256 hex digest of a local file. Returns 1 on success. */
int  vcs_sha256_file(const char *path, char out_hex[65]);

/* Pack decrypted save of title_id into out_zip_path. Returns 1 on success. */
int  vcs_pack_save_to_zip(const char *title_id,
                          const char *out_zip_path,
                          uint64_t *out_zip_size,
                          char out_sha256[65],
                          int *out_file_count,
                          char *err_buf,
                          size_t err_cap);

/* Create a local rollback backup before overwriting (keeps newest 3). */
int  vcs_create_local_rollback_backup(const char *title_id, char *err_buf, size_t err_cap);

/* Restore decrypted ZIP into title_id's encrypted PFS save container.
 * Preserves local sce_sys/param.sfo, keystone, sealedkey, and sce_pfs/.
 * Returns 1 on success. */
int  vcs_restore_save_from_zip(const char *title_id,
                               const char *zip_path,
                               int make_rollback_backup,
                               char *err_buf,
                               size_t err_cap);

/* List local rollback backup ZIPs for a given title_id (newest first). */
int  vcs_list_local_backups(const char *title_id, VcsLocalBackupItem *items, int max_items);

#endif /* VCS_PFS_SAVE_H */
