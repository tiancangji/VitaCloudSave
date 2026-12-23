#ifndef VCS_TLS_WEBDAV_H
#define VCS_TLS_WEBDAV_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VCS_DAV_MAX_HISTORY 32
#define VCS_CACERT_PATH     "ux0:app/VCS000001/data/cacert.pem"

#include "../modules/settings.h"
typedef VcsSettings VcsDavConfig;

#include "../modules/cloud_save.h"
typedef VcsMetadata VcsDavRemoteInfo;

typedef VcsSnapshot VcsDavHistoryItem;

typedef void (*VcsDavProgressFn)(float fraction, const char *stage_utf8, void *userdata);

void vcs_dav_cancel(volatile int *flag);
int  vcs_dav_load_config(VcsDavConfig *cfg);

int  vcs_dav_fetch_status(const VcsDavConfig *cfg,
                          const char *title_id,
                          VcsDavRemoteInfo *out_info,
                          VcsDavHistoryItem *out_history,
                          int max_history,
                          int *out_history_count,
                          volatile int *cancel_flag,
                          char *err_buf,
                          size_t err_cap);

int  vcs_dav_upload_save(const VcsDavConfig *cfg,
                         const char *title_id,
                         const char *title_name,
                         const char *local_zip_path,
                         const VcsDavRemoteInfo *expected,
                         uint64_t zip_size,
                         const char *sha256_hex,
                         int file_count,
                         VcsDavProgressFn progress_cb,
                         void *userdata,
                         volatile int *cancel_flag,
                         char *err_buf,
                         size_t err_cap);

int  vcs_dav_download_file(const VcsDavConfig *cfg,
                           const char *remote_rel_path,
                           const char *local_dest_path,
                           const char *expected_sha256,
                           VcsDavProgressFn progress_cb,
                           void *userdata,
                           volatile int *cancel_flag,
                           char *err_buf,
                           size_t err_cap);

int  vcs_sha256_file(const char *path, char out_hex[65]);

#ifdef __cplusplus
}
#endif

#endif /* VCS_TLS_WEBDAV_H */
