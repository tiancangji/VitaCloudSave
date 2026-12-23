#ifndef VCS_SAVE_DIRS_H
#define VCS_SAVE_DIRS_H

#include "save_limits.h"
#include <stdio.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/io/fcntl.h>

static int ensure_dir(const char *path) {
    SceIoStat st;
    return sceIoMkdir(path, 0777) >= 0 ||
           (sceIoGetstat(path, &st) >= 0 && SCE_S_ISDIR(st.st_mode));
}

static int mkdir_recursive(const char *dir) {
    char tmp[384];
    size_t len = strlen(dir);
    if (!len || len >= sizeof(tmp)) return 0;
    memcpy(tmp, dir, len + 1);
    while (len && tmp[len - 1] == '/') tmp[--len] = 0;
    char *p = strchr(tmp, ':');
    p = p ? p + 1 : tmp;
    if (*p == '/') ++p;
    if (!*p) return 1;
    for (; *p; ++p) {
        if (*p != '/') continue;
        *p = 0;
        if (!ensure_dir(tmp)) return 0;
        *p = '/';
    }
    return ensure_dir(tmp);
}

/* Both clients share a recovery marker. It records the original verified
 * backup before the first destructive write. Never replay a save on startup. */
static void recovery_path(char path[128], const char *tid) {
    snprintf(path, 128, "ux0:data/VitaCloudSave/local_backup/%s/restore.pending", tid);
}

static int recovery_pending(const char *tid) {
    char path[128];
    recovery_path(path, tid);
    SceIoStat st;
    int rc = sceIoGetstat(path, &st);
    return rc >= 0 ? 1 : ((unsigned)rc == 0x80010002U ? 0 : -1);
}

static int recovery_begin(const char *tid, const char *backup) {
    char path[128];
    recovery_path(path, tid);
    if (!backup[0]) backup = "empty";
    size_t n = strlen(backup);
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_EXCL, 0777);
    if (fd < 0) return 0;
    int ok = sceIoWrite(fd, backup, n) == (int)n;
    if (sceIoClose(fd) < 0) ok = 0;
    if (!ok) sceIoRemove(path);
    return ok;
}

static int recovery_finish(const char *tid) {
    char path[128];
    recovery_path(path, tid);
    return sceIoRemove(path) >= 0;
}

/* Rotate only our automatic backups. A failed enumeration never triggers deletion. */
static void rotate_auto(const char *tid, const char *protect) {
    char dir[128], path[192], newest[3][32];
    snprintf(dir,sizeof(dir),"ux0:data/VitaCloudSave/local_backup/%s",tid);
    int count=0;
    for (int pass=0; pass<2; ++pass) {
        SceUID fd=sceIoDopen(dir);
        if (fd<0) return;
        SceIoDirent ent;
        int rc;
        for (;;) {
            memset(&ent,0,sizeof(ent));
            rc=sceIoDread(fd,&ent);
            if (rc<=0) break;
            if (SCE_S_ISDIR(ent.d_stat.st_mode) || !vcs_auto_backup_name(ent.d_name)) continue;
            if (!pass) {
                int slot=vcs_history_slot(newest,32,&count,3,ent.d_name);
                if (slot>=0) memcpy(newest[slot],ent.d_name,32);
            } else if (strcmp(ent.d_name,newest[2])<0) {
                snprintf(path,sizeof(path),"%s/%s",dir,ent.d_name);
                if (strcmp(path,protect)) sceIoRemove(path);
            }
        }
        if (sceIoDclose(fd)<0 || rc<0 || count<3) return;
    }
}

/* Only operate below the decrypted PFS mount. Never clear system directories. */
static int clear_save_dir(const char *path, int depth) {
    if (depth > VCS_MAX_DEPTH) return 0;
    SceUID fd = sceIoDopen(path);
    if (fd < 0) return 0;
    int ok = 1;
    while (ok) {
        SceIoDirent ent;
        memset(&ent, 0, sizeof(ent));
        int rc = sceIoDread(fd, &ent);
        if (rc <= 0) { ok = rc == 0; break; }
        const char *name = ent.d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (!depth && (!strcmp(name, "sce_sys") || !strcmp(name, "sce_pfs"))) continue;
        char child[384];
        size_t base = strlen(path), n = strlen(name);
        if (!n || base + n + 2 > sizeof(child)) { ok = 0; break; }
        memcpy(child, path, base);
        child[base] = '/';
        memcpy(child + base + 1, name, n + 1);
        if (SCE_S_ISDIR(ent.d_stat.st_mode))
            ok = clear_save_dir(child, depth + 1) && sceIoRmdir(child) >= 0;
        else
            ok = sceIoRemove(child) >= 0;
    }
    return sceIoDclose(fd) >= 0 && ok;
}

#endif
