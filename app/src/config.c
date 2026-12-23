#include "../../modules/server.h"
#include "../../modules/log_limit.h"
#include "config.h"
#include "../../modules/settings_io.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/rtc.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void trim_inplace(char *s) {
    char *p = s;
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    if (p != s)
        memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n'))
        s[--len] = '\0';
}

void vcs_ensure_dirs(void) {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(VCS_DATA_DIR, 0777);
    sceIoMkdir(VCS_BACKUP_DIR, 0777);
    sceIoMkdir(VCS_TMP_DIR, 0777);
}

void vcs_log(const char *fmt, ...) {
    vcs_rotate_log(VCS_LOG_PATH, VCS_LOG_PATH ".1");
    FILE *f = fopen(VCS_LOG_PATH, "a");
    if (!f)
        return;

    SceDateTime dt;
    if (sceRtcGetCurrentClockLocalTime(&dt) >= 0) {
        fprintf(f, "[%04d-%02d-%02d %02d:%02d:%02d] ",
                dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
    }

    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

void vcs_config_defaults(VcsConfig *cfg) { vcs_settings_defaults(cfg); }
int vcs_config_load(VcsConfig *cfg) { return vcs_load_settings(cfg); }

int vcs_config_save(const VcsConfig *cfg) {
    vcs_ensure_dirs();
    const char *tmp = VCS_CONFIG_PATH ".tmp";
    const char *bak = VCS_CONFIG_PATH ".bak";
    FILE *f = fopen(tmp, "w");
    if (!f) return 0;
    int ok = fprintf(f, "# VitaCloudSave WebDAV Configuration\n"
                     "webdav_url=%s\nremote_root=%s\nusername=%s\npassword=%s\n"
                     "device_name=%s\nmax_history=%d\nverify_ssl=%d\n",
                     cfg->webdav_url, cfg->remote_root, cfg->username, cfg->password,
                     cfg->device_name, cfg->max_history, cfg->verify_ssl) > 0;
    if (fclose(f) != 0 || !ok) goto failed;
    SceIoStat stat;
    int had_original = sceIoGetstat(VCS_CONFIG_PATH, &stat) >= 0;
    if (had_original) {
        sceIoRemove(bak);
        if (sceIoRename(VCS_CONFIG_PATH, bak) < 0) goto failed;
    }
    if (sceIoRename(tmp, VCS_CONFIG_PATH) < 0) {
        if (had_original) sceIoRename(bak, VCS_CONFIG_PATH);
        goto failed;
    }
    sceIoRemove(bak);
    return 1;
failed:
    sceIoRemove(tmp);
    return 0;
}

int vcs_config_is_ready(const VcsConfig *cfg) {
    return vcs_server_url(cfg->webdav_url) && cfg->username[0] != '\0' && cfg->password[0] != '\0';
}

int vcs_consume_launch_title_id(char *out_title_id, size_t cap) {
    if (!out_title_id || cap < 10)
        return 0;
    out_title_id[0] = '\0';

    FILE *f = fopen(VCS_LAUNCH_PATH, "r");
    if (!f)
        return 0;

    char buf[64];
    memset(buf, 0, sizeof(buf));
    if (fgets(buf, sizeof(buf), f)) {
        trim_inplace(buf);
    }
    fclose(f);
    sceIoRemove(VCS_LAUNCH_PATH);

    if (strlen(buf) == 9) {
        int valid = 1;
        for (int i = 0; i < 9; i++) {
            if (!isalnum((unsigned char)buf[i])) {
                valid = 0;
                break;
            }
        }
        if (valid) {
            snprintf(out_title_id, cap, "%s", buf);
            return 1;
        }
    }
    return 0;
}
