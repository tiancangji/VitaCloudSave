#ifndef VCS_WEBDAV_H
#define VCS_WEBDAV_H

#include "config.h"

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define VCS_MAX_HISTORY_ITEMS 32

#include "../../modules/cloud_save.h"
typedef VcsMetadata VcsRemoteInfo;

typedef VcsSnapshot VcsHistoryItem;

typedef void (*VcsProgressFn)(float progress_0_to_1, double speed_kbs, const char *stage, void *userdata);

int  vcs_net_init(void);
void vcs_net_term(void);

int  vcs_webdav_test(const VcsConfig *cfg, char *err_buf, size_t err_cap);

int  vcs_webdav_fetch_status(const VcsConfig *cfg,
                             const char *title_id,
                             VcsRemoteInfo *out_info,
                             VcsHistoryItem *out_history,
                             int max_history,
                             int *out_history_count,
                             char *err_buf,
                             size_t err_cap);

int  vcs_webdav_upload_save(const VcsConfig *cfg,
                            const char *title_id,
                            const char *title_name,
                            const char *local_zip_path,
                         const VcsRemoteInfo *expected,
                            uint64_t zip_size,
                            const char *sha256_hex,
                            int file_count,
                            VcsProgressFn progress_cb,
                            void *userdata,
                            char *err_buf,
                            size_t err_cap);

int  vcs_webdav_download_file(const VcsConfig *cfg,
                              const char *remote_rel_path,
                              const char *local_dest_path,
                              const char *expected_sha256,
                              VcsProgressFn progress_cb,
                              void *userdata,
                              char *err_buf,
                              size_t err_cap);

#endif /* VCS_WEBDAV_H */
