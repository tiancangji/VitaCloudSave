#ifndef VCS_CONFIG_H
#define VCS_CONFIG_H

#include <stddef.h>

#define VCS_TITLE_ID        "VCS000001"
#define VCS_DATA_DIR        "ux0:data/VitaCloudSave"
#define VCS_CONFIG_PATH     "ux0:data/VitaCloudSave/config.ini"
#define VCS_LAUNCH_PATH     "ux0:data/VitaCloudSave/launch.txt"
#define VCS_BACKUP_DIR      "ux0:data/VitaCloudSave/local_backup"
#define VCS_TMP_DIR         "ux0:data/VitaCloudSave/tmp"
#define VCS_LOG_PATH        "ux0:data/VitaCloudSave/vitacloud.log"
#define VCS_CACERT_PATH     "app0:data/cacert.pem"

#include "../../modules/settings.h"
typedef VcsSettings VcsConfig;

void vcs_ensure_dirs(void);
void vcs_config_defaults(VcsConfig *cfg);
int  vcs_config_load(VcsConfig *cfg);
int  vcs_config_save(const VcsConfig *cfg);
int  vcs_config_is_ready(const VcsConfig *cfg);

/* Consumes launch.txt if present and valid (9-char title ID). Returns 1 if loaded. */
int  vcs_consume_launch_title_id(char *out_title_id, size_t cap);

void vcs_log(const char *fmt, ...);

#endif /* VCS_CONFIG_H */
