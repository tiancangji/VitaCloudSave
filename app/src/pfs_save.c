#include "pfs_save.h"
#include "config.h"
#include "game_info.h"
#include "../../modules/pfs_common.h"

#include <mbedtls/sha256.h>
#include <psp2/appmgr.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/rtc.h>
#include <taihen.h>
#include <zip.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int _vshKernelSearchModuleByName(const char *module_name, SceUInt64 *unk);

static int g_pfs_ready = 0;

static int file_exists_stat(const char *path) {
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

#include "../../modules/save_dirs.h"

int vcs_restore_pending(const char *title_id) {
    return recovery_pending(title_id);
}

int vcs_pfs_init(char *err_buf, size_t err_cap) {
    if (g_pfs_ready)
        return 0;

    SceUInt64 search_unk[2] = {0, 0};
    if (_vshKernelSearchModuleByName("VcsPfsKernel", search_unk) < 0) {
        const char *kpath = "ux0:app/" VCS_TITLE_ID "/sce_module/vcs_pfs_kernel.skprx";
        if (!file_exists_stat(kpath)) {
            snprintf(err_buf, err_cap, "缺少内核辅助模块: %s", kpath);
            vcs_log("pfs_init error: %s", err_buf);
            return -1;
        }
        SceUID kmod = taiLoadKernelModule(kpath, 0, NULL);
        if (kmod < 0) {
            snprintf(err_buf, err_cap, "加载 PFS 内核模块失败 (0x%08X)", (unsigned)kmod);
            vcs_log("pfs_init error: %s", err_buf);
            return kmod;
        }
        int res = taiStartKernelModule(kmod, 0, NULL, 0, NULL, NULL);
        if (res < 0) {
            taiStopUnloadKernelModule(kmod, 0, NULL, 0, NULL, NULL);
            snprintf(err_buf, err_cap, "启动 PFS 内核模块失败 (0x%08X)", (unsigned)res);
            vcs_log("pfs_init error: %s", err_buf);
            return res;
        }
    }

    const char *upath = "ux0:app/" VCS_TITLE_ID "/sce_module/vcs_pfs_user.suprx";
    if (!file_exists_stat(upath))
        upath = "app0:sce_module/vcs_pfs_user.suprx";

    SceUID umod = sceKernelLoadStartModule(upath, 0, NULL, 0, NULL, NULL);
    if (umod < 0) {
        snprintf(err_buf, err_cap, "加载 PFS 用户模块失败 (0x%08X)", (unsigned)umod);
        vcs_log("pfs_init error: %s", err_buf);
        return umod;
    }

    g_pfs_ready = 1;
    /* Unmount our own app's default savedata0: slot (0x3ED) so we can mount target games' saves! */
    sceAppMgrUmount("savedata0:");
    vcs_log("PFS kernel/user modules initialized (savedata0: released).");
    return 0;
}

int vcs_pfs_is_ready(void) {
    return g_pfs_ready;
}

static int try_mount_variant(const char *proc_tid, const char *path, int use_klic, char *out_mp, size_t mp_cap) {
    uint8_t klicensee[16];
    memset(klicensee, 0, sizeof(klicensee));
    memset(out_mp, 0, mp_cap);

    VcsMountIdArgs args;
    memset(&args, 0, sizeof(args));
    args.process_titleid = proc_tid;
    args.path = path;
    args.desired_mount_point = NULL;
    args.klicensee = use_klic ? klicensee : NULL;
    args.mount_point = out_mp;
    args.id = 0x3ED;

    int res = vcsUserMountById(&args);
    vcs_log("mount try(tid=%s, path='%s', klic=%d) -> 0x%08X mp='%s'",
            proc_tid ? proc_tid : "NULL", path, use_klic, (unsigned)res, out_mp);
    return (res >= 0 && !out_mp[0]) ? -1 : res;
}

static int pfs_mount_savedata(const char *title_id, const char *save_path, char *out_mount_point, size_t mp_cap) {
    if (!g_pfs_ready || vcs_is_title_running(title_id) != 0)
        return -1;

    /* Ensure savedata0: is not occupied */
    sceAppMgrUmount("savedata0:");

    char path_no_slash[256];
    snprintf(path_no_slash, sizeof(path_no_slash), "%s", save_path);
    size_t plen = strlen(path_no_slash);
    while (plen > 1 && path_no_slash[plen - 1] == '/')
        path_no_slash[--plen] = '\0';

    char path_with_slash[256];
    snprintf(path_with_slash, sizeof(path_with_slash), "%s/", path_no_slash);

    /* 1. Proven 3.65 optimal path: no trailing slash, app titleid, NULL klicensee (uses sealedkey) */
    if (try_mount_variant(VCS_TITLE_ID, path_no_slash, 0, out_mount_point, mp_cap) >= 0)
        return 0;
    /* 2. Fallbacks for edge cases */
    if (try_mount_variant(title_id, path_no_slash, 0, out_mount_point, mp_cap) >= 0)
        return 0;
    if (try_mount_variant(VCS_TITLE_ID, path_no_slash, 1, out_mount_point, mp_cap) >= 0)
        return 0;
    if (try_mount_variant(title_id, path_with_slash, 0, out_mount_point, mp_cap) >= 0)
        return 0;

    return -1;
}

static int pfs_umount_savedata(const char *mount_point) {
    if (mount_point && mount_point[0]) {
        int res = sceAppMgrUmount(mount_point);
        if (res < 0)
            vcs_log("sceAppMgrUmount(%s) warning: 0x%08X", mount_point, (unsigned)res);
        return res >= 0;
    }
    return 0;
}

static int should_skip_rel_path(const char *rel) {
    if (strncmp(rel, "sce_pfs", 7) == 0 && (rel[7] == '\0' || rel[7] == '/'))
        return 1;
    if (strcmp(rel, "sce_sys/keystone") == 0)
        return 1;
    if (strcmp(rel, "sce_sys/sealedkey") == 0)
        return 1;
    if (strcmp(rel, "sce_sys/param.sfo") == 0)
        return 1;
    return 0;
}

static int zip_add_dir_recursive(zip_t *za, const char *base_dir, const char *rel_dir, int *file_count,
                                 uint64_t *unpacked, uint32_t *cd_size, int depth) {
    if (depth > VCS_MAX_DEPTH)
        return 0;

    char full_dir[512];
    if (rel_dir[0])
        snprintf(full_dir, sizeof(full_dir), "%s/%s", base_dir, rel_dir);
    else
        snprintf(full_dir, sizeof(full_dir), "%s", base_dir);

    SceUID dfd = sceIoDopen(full_dir);
    if (dfd < 0)
        return 0;

    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    int dr;
    while ((dr = sceIoDread(dfd, &ent)) > 0) {
        if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0) {
            memset(&ent, 0, sizeof(ent));
            continue;
        }

        char child_rel[512];
        if (rel_dir[0])
            snprintf(child_rel, sizeof(child_rel), "%s/%s", rel_dir, ent.d_name);
        else
            snprintf(child_rel, sizeof(child_rel), "%s", ent.d_name);

        if (!vcs_valid_entry(child_rel) ||
            strlen(child_rel) + !!SCE_S_ISDIR(ent.d_stat.st_mode) > VCS_MAX_NAME) {
            sceIoDclose(dfd);
            return 0;
        }
        if (should_skip_rel_path(child_rel)) {
            memset(&ent, 0, sizeof(ent));
            continue;
        }

        *cd_size += 46U + strlen(child_rel) + !!SCE_S_ISDIR(ent.d_stat.st_mode);
        if (*cd_size > VCS_MAX_CD_BYTES) { sceIoDclose(dfd); return 0; }
        char child_full[512];
        snprintf(child_full, sizeof(child_full), "%s/%s", base_dir, child_rel);

        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            if (zip_dir_add(za, child_rel, ZIP_FL_ENC_UTF_8) < 0 ||
                !zip_add_dir_recursive(za, base_dir, child_rel, file_count, unpacked, cd_size, depth + 1)) {
                sceIoDclose(dfd);
                return 0;
            }
        } else {
            if ((uint64_t)ent.d_stat.st_size > VCS_MAX_BYTES - *unpacked) {
                sceIoDclose(dfd);
                return 0;
            }
            *unpacked += (uint64_t)ent.d_stat.st_size;
            zip_source_t *src = zip_source_file(za, child_full, 0, 0);
            if (!src) {
                vcs_log("zip_source_file failed: %s", child_full);
                sceIoDclose(dfd);
                return 0;
            }
            zip_int64_t idx = zip_file_add(za, child_rel, src, ZIP_FL_OVERWRITE | ZIP_FL_ENC_UTF_8);
            if (idx < 0) {
                zip_source_free(src);
                vcs_log("zip_file_add failed: %s", child_rel);
                sceIoDclose(dfd);
                return 0;
            }
            zip_set_file_compression(za, (zip_uint64_t)idx, ZIP_CM_DEFLATE, 6);
            (*file_count)++;
        }
        memset(&ent, 0, sizeof(ent));
    }
    return sceIoDclose(dfd) >= 0 && dr == 0;
}

int vcs_sha256_file(const char *path, char out_hex[65]) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);

    uint8_t buf[32768];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        mbedtls_sha256_update(&ctx, buf, n);
    }
    int failed = ferror(f);
    if (fclose(f) || failed) { mbedtls_sha256_free(&ctx); return 0; }

    uint8_t digest[32];
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);

    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2] = hex[(digest[i] >> 4) & 0xF];
        out_hex[i * 2 + 1] = hex[digest[i] & 0xF];
    }
    out_hex[64] = '\0';
    return 1;
}

int vcs_pack_save_to_zip(const char *title_id,
                         const char *out_zip_path,
                         uint64_t *out_zip_size,
                         char out_sha256[65],
                         int *out_file_count,
                         char *err_buf,
                         size_t err_cap) {
    char save_dir[256];
    snprintf(save_dir, sizeof(save_dir), "ux0:user/00/savedata/%s", title_id);

    if (!file_exists_stat(save_dir)) {
        snprintf(err_buf, err_cap, "本地未找到该游戏的存档目录");
        return 0;
    }

    char mount_point[32];
    if (pfs_mount_savedata(title_id, save_dir, mount_point, sizeof(mount_point)) < 0) {
        snprintf(err_buf, err_cap, "PFS 解密挂载存档失败（请确认游戏已关闭）");
        return 0;
    }

    sceIoRemove(out_zip_path);
    int zerr = 0;
    zip_t *za = zip_open(out_zip_path, ZIP_CREATE | ZIP_TRUNCATE, &zerr);
    if (!za) {
        pfs_umount_savedata(mount_point);
        snprintf(err_buf, err_cap, "创建本地 ZIP 失败 (err=%d)", zerr);
        return 0;
    }

    int files = 0;
    uint64_t unpacked = 0;
    uint32_t cd_size = 0;
    int ok = mount_point[0] && zip_add_dir_recursive(za, mount_point, "", &files, &unpacked, &cd_size, 0);
    if (ok && files == 0) {
        zip_discard(za);
        pfs_umount_savedata(mount_point);
        snprintf(err_buf, err_cap, "该游戏本地存档目录为空");
        return 0;
    }

    if (!ok || zip_close(za) < 0) {
        zip_discard(za);
        pfs_umount_savedata(mount_point);
        sceIoRemove(out_zip_path);
        snprintf(err_buf, err_cap, "打包失败，请检查读写、路径长度及 128 MiB 限制");
        return 0;
    }

    if (!pfs_umount_savedata(mount_point)) {
        snprintf(err_buf, err_cap, "存档卸载失败，请关闭游戏后重试");
        return 0;
    }

    SceIoStat st;
    if (sceIoGetstat(out_zip_path, &st) < 0) {
        snprintf(err_buf, err_cap, "读取打包后的 ZIP 失败");
        return 0;
    }
    if (st.st_size < 22 || st.st_size > VCS_MAX_BYTES) {
        sceIoRemove(out_zip_path);
        snprintf(err_buf, err_cap, "ZIP 无效或超过 128 MiB");
        return 0;
    }
    if (out_zip_size)
        *out_zip_size = (uint64_t)st.st_size;
    if (out_file_count)
        *out_file_count = files;
    if (out_sha256 && !vcs_sha256_file(out_zip_path, out_sha256)) {
        snprintf(err_buf, err_cap, "计算 ZIP SHA-256 校验失败");
        return 0;
    }
    return 1;
}

int vcs_list_local_backups(const char *title_id, VcsLocalBackupItem *items, int max_items) {
    char dir[256];
    snprintf(dir, sizeof(dir), "%s/%s", VCS_BACKUP_DIR, title_id);

    SceUID dfd = sceIoDopen(dir);
    if (dfd < 0)
        return 0;

    int count = 0;
    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(dfd, &ent) > 0) {
        size_t nlen = strlen(ent.d_name);
        if (!SCE_S_ISDIR(ent.d_stat.st_mode) && nlen > 4 && !strcmp(ent.d_name + nlen - 4, ".zip") &&
            nlen < sizeof(items[0].filename) && strlen(dir) + nlen + 2 <= sizeof(items[0].full_path)) {
            int slot = vcs_backup_slot(items, sizeof(*items), &count, max_items, ent.d_name);
            if (slot >= 0) {
                VcsLocalBackupItem *item = &items[slot];
                memcpy(item->filename, ent.d_name, nlen + 1);
                snprintf(item->full_path, sizeof(item->full_path), "%s/%s", dir, ent.d_name);
                item->size = (uint64_t)ent.d_stat.st_size;
                item->mtime = 0;
                sceRtcGetTime_t(&ent.d_stat.st_mtime, &item->mtime);
            }
        }
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(dfd);
    return count;
}

static int create_local_rollback_backup_out(const char *title_id, char *out_zip_path, size_t out_cap,
                                            char *err_buf, size_t err_cap) {
    char dir[256];
    snprintf(dir, sizeof(dir), "%s/%s", VCS_BACKUP_DIR, title_id);
    int dir_ok = mkdir_recursive(dir);

    SceDateTime dt;
    sceRtcGetCurrentClockLocalTime(&dt);
    char zip_path[320];
    snprintf(zip_path, sizeof(zip_path), "%s/pre_restore_%04d%02d%02d_%02d%02d%02d.zip",
             dir, dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);

    if (!dir_ok || file_exists_stat(zip_path)) {
        snprintf(err_buf, err_cap, "备份目录不可用或同名备份已存在，请稍后重试");
        return 0;
    }
    uint64_t sz = 0;
    int fcnt = 0;
    if (!vcs_pack_save_to_zip(title_id, zip_path, &sz, NULL, &fcnt, err_buf, err_cap))
        return 0;

    if (out_zip_path && out_cap > 0)
        snprintf(out_zip_path, out_cap, "%s", zip_path);

    return 1;
}

static int unique_zip_paths(zip_t *za,int n) {
    VcsPath *paths=calloc(n,sizeof(*paths));
    if (!paths) return 0;
    int ok=1;
    for (int i=0;i<n;i++) {
        const char *name=zip_get_name(za,i,ZIP_FL_ENC_UTF_8);
        if (!name || !vcs_insert_path(paths,i,name,strlen(name))) { ok=0; break; }
    }
    free(paths);
    return ok;
}

int vcs_create_local_rollback_backup(const char *title_id, char *err_buf, size_t err_cap) {
    char path[320];
    if (!create_local_rollback_backup_out(title_id, path, sizeof(path), err_buf, err_cap)) return 0;
    rotate_auto(title_id, path);
    return 1;
}

int vcs_restore_save_from_zip(const char *title_id,
                              const char *zip_path,
                              int make_rollback_backup,
                              char *err_buf,
                              size_t err_cap) {
    char save_dir[256];
    snprintf(save_dir, sizeof(save_dir), "ux0:user/00/savedata/%s", title_id);

    if (!file_exists_stat(save_dir)) {
        snprintf(err_buf, err_cap, "本地尚无存档容器：请先启动该游戏到标题画面再退出，然后重试下载");
        return 0;
    }

    SceIoStat st;
    if (sceIoGetstat(zip_path, &st) < 0 || st.st_size < 22 || st.st_size > VCS_MAX_BYTES) {
        snprintf(err_buf, err_cap, "ZIP 无效或超过 128 MiB");
        return 0;
    }
    int zerr = 0;
    zip_t *za = zip_open(zip_path, ZIP_RDONLY | ZIP_CHECKCONS, &zerr);
    if (!za) {
        snprintf(err_buf, err_cap, "云端 ZIP 损坏或无法打开 (err=%d)", zerr);
        return 0;
    }
    zip_int64_t num_entries = zip_get_num_entries(za, 0);
    if (num_entries <= 0 || num_entries > VCS_MAX_CD_BYTES / 46) {
        zip_close(za);
        snprintf(err_buf, err_cap, "ZIP 条目数量异常");
        return 0;
    }

    uint8_t *io_buf = (uint8_t *)malloc(65536);
    if (!io_buf) {
        zip_close(za);
        snprintf(err_buf, err_cap, "内存不足");
        return 0;
    }

    if (!unique_zip_paths(za,(int)num_entries)) {
        free(io_buf); zip_close(za);
        snprintf(err_buf,err_cap,"ZIP 存在重复或冲突路径，或内存不足");
        return 0;
    }
    /* Pass 1: Full dry-run decompression & CRC verification BEFORE backing up or clearing local save */
    int valid_files = 0;
    uint64_t total = 0;
    for (zip_int64_t i = 0; i < num_entries; i++) {
        const char *name = zip_get_name(za, (zip_uint64_t)i, ZIP_FL_ENC_UTF_8);
        if (!vcs_valid_entry(name)) {
            free(io_buf); zip_close(za);
            snprintf(err_buf, err_cap, "ZIP 文件路径无效或过长");
            return 0;
        }
        size_t nlen = strlen(name);
        if (nlen == 0 || name[nlen - 1] == '/' || should_skip_rel_path(name))
            continue;
        zip_stat_t zs;
        if (zip_stat_index(za, (zip_uint64_t)i, 0, &zs) < 0 || !(zs.valid & ZIP_STAT_SIZE) ||
            zs.size > VCS_MAX_BYTES - total) {
            free(io_buf); zip_close(za);
            snprintf(err_buf, err_cap, "ZIP 条目大小无效或解压总量超过 128 MiB");
            return 0;
        }
        total += zs.size;
        zip_file_t *zf = zip_fopen_index(za, (zip_uint64_t)i, 0);
        if (!zf) {
            free(io_buf);
            snprintf(err_buf, err_cap, "ZIP 预检失败（无法打开条目）: %s", name);
            zip_close(za);
            return 0;
        }
        zip_int64_t nr;
        int rerr = 0;
        uint64_t actual = 0;
        while ((nr = zip_fread(zf, io_buf, 65536)) > 0) {
            actual += (uint64_t)nr;
            if (actual > zs.size) break;
        }
        if (nr < 0 || actual != zs.size) rerr = 1;
        if (zip_fclose(zf) != 0 || rerr) {
            free(io_buf);
            snprintf(err_buf, err_cap, "ZIP 完整性预检失败（文件损坏，未动本机存档）: %s", name);
            zip_close(za);
            return 0;
        }
        valid_files++;
    }
    if (valid_files == 0) {
        free(io_buf);
        zip_close(za);
        snprintf(err_buf, err_cap, "压缩包中不包含可恢复的有效存档文件");
        return 0;
    }

    /* -1 is verification only, 0 is the nested rollback, 1 is a user restore. */
    if (make_rollback_backup < 0) {
        free(io_buf); zip_close(za);
        return 1;
    }
    int prior_recovery = recovery_pending(title_id);
    if (prior_recovery < 0 && make_rollback_backup) {
        free(io_buf); zip_close(za);
        snprintf(err_buf,err_cap,"无法读取恢复标记，请检查存储卡");
        return 0;
    }
    char rollback_zip[320] = {0};
    if (make_rollback_backup) {
        char bak_err[128] = {0};
        if (!create_local_rollback_backup_out(title_id, rollback_zip, sizeof(rollback_zip), bak_err, sizeof(bak_err))) {
            rollback_zip[0] = '\0';
            if (strcmp(bak_err, "该游戏本地存档目录为空") != 0) {
                free(io_buf);
                zip_close(za);
                snprintf(err_buf, err_cap, "覆盖前自动备份失败，已中止覆盖：%s", bak_err);
                return 0;
            }
            vcs_log("Rollback backup skipped for empty container %s: %s", title_id, bak_err);
        }
    }

    if (rollback_zip[0] && !vcs_restore_save_from_zip(title_id, rollback_zip, -1, err_buf, err_cap)) {
        free(io_buf); zip_close(za);
        sceIoRemove(rollback_zip);
        snprintf(err_buf, err_cap, "本机备份回读校验失败，未覆盖存档");
        return 0;
    }

    char mount_point[32];
    if (pfs_mount_savedata(title_id, save_dir, mount_point, sizeof(mount_point)) < 0) {
        free(io_buf);
        zip_close(za);
        snprintf(err_buf, err_cap, "PFS 挂载失败（请确认游戏已关闭）");
        return 0;
    }

    int own_marker = make_rollback_backup && !prior_recovery;
    if (vcs_is_title_running(title_id) != 0 ||
        (own_marker && !recovery_begin(title_id, rollback_zip))) {
        pfs_umount_savedata(mount_point);
        free(io_buf); zip_close(za);
        snprintf(err_buf, err_cap, "游戏状态改变或无法记录恢复进度，已中止");
        return 0;
    }
    /* Clean old save files while keeping sce_sys/ and sce_pfs/ intact */
    int extracted = 0;
    int write_ok = mount_point[0] && clear_save_dir(mount_point, 0);
    char primary_err[192] = {0};
    if (!write_ok) snprintf(primary_err, sizeof(primary_err), "清理旧存档失败");
    for (zip_int64_t i = 0; write_ok && i < num_entries; i++) {
        const char *name = zip_get_name(za, (zip_uint64_t)i, ZIP_FL_ENC_UTF_8);
        if (!vcs_valid_entry(name)) { write_ok = 0; break; }
        if (should_skip_rel_path(name)) continue;
        char dst_path[384];
        if ((size_t)snprintf(dst_path, sizeof(dst_path), "%s/%s", mount_point, name) >= sizeof(dst_path)) {
            write_ok = 0;
            break;
        }
        if (name[strlen(name) - 1] == '/') {
            write_ok = mkdir_recursive(dst_path);
            continue;
        }
        char *slash = strrchr(dst_path, '/');
        if (slash && slash > dst_path + strlen(mount_point)) {
            *slash = '\0';
            if (!mkdir_recursive(dst_path)) { write_ok = 0; break; }
            *slash = '/';
        }

        zip_file_t *zf = zip_fopen_index(za, (zip_uint64_t)i, 0);
        if (!zf) {
            snprintf(primary_err, sizeof(primary_err), "打开 ZIP 条目失败: %s", name);
            write_ok = 0;
            break;
        }

        FILE *out = fopen(dst_path, "wb");
        if (!out) {
            zip_fclose(zf);
            snprintf(primary_err, sizeof(primary_err), "写入存档文件失败: %s", name);
            write_ok = 0;
            break;
        }

        zip_int64_t nread;
        int read_err = 0;
        while ((nread = zip_fread(zf, io_buf, 65536)) > 0) {
            if (fwrite(io_buf, 1, (size_t)nread, out) != (size_t)nread) {
                snprintf(primary_err, sizeof(primary_err), "磁盘写入失败（请检查存储空间）");
                read_err = 1;
                break;
            }
        }
        if (nread < 0) read_err = 1;
        if (fclose(out) != 0) read_err = 1;
        if (zip_fclose(zf) != 0 || read_err) {
            if (!primary_err[0])
                snprintf(primary_err, sizeof(primary_err), "解压校验失败（文件损坏）: %s", name);
            write_ok = 0;
            break;
        }
        extracted++;
    }

    free(io_buf);
    if (!pfs_umount_savedata(mount_point)) {
        write_ok = 0;
        snprintf(primary_err, sizeof(primary_err), "存档卸载失败");
    }
    zip_close(za);

    if (!write_ok || extracted == 0) {
        if (!primary_err[0])
            snprintf(primary_err, sizeof(primary_err), "存档目录创建或写入失败");
        if (rollback_zip[0]) {
            char rb_err[128] = {0};
            if (vcs_restore_save_from_zip(title_id, rollback_zip, 0, rb_err, sizeof(rb_err))) {
                if (own_marker) recovery_finish(title_id);
                snprintf(err_buf, err_cap, "%s（已自动回滚原存档）", primary_err);
            } else {
                snprintf(err_buf, err_cap, "%s；且自动回滚失败(%s)，请手动从本机备份恢复",
                         primary_err, rb_err[0] ? rb_err : "未知错误");
            }
        } else {
            snprintf(err_buf, err_cap, "%s", primary_err);
        }
        return 0;
    }

    if (make_rollback_backup && !recovery_finish(title_id)) {
        snprintf(err_buf, err_cap, "存档已写入，但未能清除恢复标记，请核对备份");
        return 0;
    }
    if (!prior_recovery && rollback_zip[0]) rotate_auto(title_id, rollback_zip);
    vcs_log("Restored %d files to %s", extracted, title_id);
    return 1;
}
