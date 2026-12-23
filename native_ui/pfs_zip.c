#include "pfs_zip.h"
#include "tls_webdav.h"
#include "../modules/pfs_common.h"

#include <psp2/appmgr.h>
#include "../modules/game_state.h"
extern void ui_log(const char *fmt, ...);
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/rtc.h>
#include <taihen.h>
#include <zlib.h>

#include <stdlib.h>
#include <string.h>

int _vshKernelSearchModuleByName(const char *module_name, SceUInt64 *unk);

extern int vcs_pfs_cancelled(void);
extern int vcs_commit_begin(void);
static int g_pfs_ready = 0;

static int path_exists(const char *path) {
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

#include "../modules/save_dirs.h"

int vcs_restore_pending(const char *title_id) {
    return recovery_pending(title_id);
}

static int should_skip_rel(const char *rel) {
    if (!rel || !rel[0]) return 1;
    if (rel[0] == '/' || strchr(rel, '\\') != NULL || strchr(rel, ':') != NULL) return 1;
    /* Check each path component for ".." */
    const char *p = rel;
    while (*p) {
        const char *sl = strchr(p, '/');
        size_t clen = sl ? (size_t)(sl - p) : strlen(p);
        if (clen == 2 && p[0] == '.' && p[1] == '.') return 1;
        if (!sl) break;
        p = sl + 1;
    }
    if (strncmp(rel, "sce_pfs", 7) == 0 && (rel[7] == '\0' || rel[7] == '/')) return 1;
    if (strcmp(rel, "sce_sys/keystone") == 0)  return 1;
    if (strcmp(rel, "sce_sys/sealedkey") == 0) return 1;
    if (strcmp(rel, "sce_sys/param.sfo") == 0) return 1;
    return 0;
}

int vcs_pfs_ensure_ready(char *err_buf, size_t err_cap) {
    if (g_pfs_ready)
        return 0;

    SceUInt64 search_unk[2] = {0, 0};
    if (_vshKernelSearchModuleByName("VcsPfsKernel", search_unk) < 0) {
        const char *kpath = "ux0:app/VCS000001/sce_module/vcs_pfs_kernel.skprx";
        if (!path_exists(kpath)) {
            sceClibSnprintf(err_buf, err_cap, "缺少 PFS 内核模块，请确认已安装 VitaCloudSave.vpk");
            return -1;
        }
        SceUID kmod = taiLoadKernelModule(kpath, 0, NULL);
        if (kmod < 0) {
            sceClibSnprintf(err_buf, err_cap, "加载 PFS 内核模块失败 (0x%08X)", (unsigned)kmod);
            return kmod;
        }
        int r = taiStartKernelModule(kmod, 0, NULL, 0, NULL, NULL);
        if (r < 0) {
            taiStopUnloadKernelModule(kmod, 0, NULL, 0, NULL, NULL);
            sceClibSnprintf(err_buf, err_cap, "启动 PFS 内核模块失败 (0x%08X)", (unsigned)r);
            return r;
        }
    }

    const char *upath = "ux0:app/VCS000001/sce_module/vcs_pfs_user.suprx";
    SceUID umod = sceKernelLoadStartModule(upath, 0, NULL, 0, NULL, NULL);
    if (umod < 0) {
        sceClibSnprintf(err_buf, err_cap, "加载 PFS 用户模块失败 (0x%08X)", (unsigned)umod);
        return umod;
    }

    g_pfs_ready = 1;
    return 0;
}

static int mount_pfs_savedata(const char *title_id, char out_mp[16]) {
    if (vcs_is_game_running(title_id) != 0) return -1;
    sceAppMgrUmount("savedata0:");

    char path[256];
    sceClibSnprintf(path, sizeof(path), "ux0:user/00/savedata/%s", title_id);

    const char *tids[3] = { "NPXS19999", "VCS000001", title_id };
    for (int i = 0; i < 3; i++) {
        memset(out_mp, 0, 16);
        VcsMountIdArgs args;
        memset(&args, 0, sizeof(args));
        args.process_titleid     = tids[i];
        args.path                = path;
        args.desired_mount_point = NULL;
        args.klicensee           = NULL;
        args.mount_point         = out_mp;
        args.id                  = 0x3ED;
        if (vcsUserMountById(&args) >= 0 && out_mp[0])
            return 0;
    }
    return -1;
}

/* ==================== Streaming PKZIP Writer (DEFLATE via libz) ==================== */

typedef struct {
    char     name[256];
    uint16_t name_len;
    uint16_t method;
    uint32_t crc;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_off;
    uint16_t dos_time;
    uint16_t dos_date;
} ZipRec;

typedef struct {
    SceUID   fd;
    uint32_t cur_off;
    uint32_t unpacked;
    int files;
    ZipRec  *recs;
    int      count;
    int      cap;
    uint16_t dos_time;
    uint16_t dos_date;
    uint8_t *in_buf;
    uint8_t *out_buf;
} ZipWriter;

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint16_t get_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int zw_write_all(SceUID fd, const void *buf, uint32_t len) {
    return sceIoWrite(fd, buf, len) == (int)len;
}

static int zw_add_file(ZipWriter *zw, const char *full_path, const char *rel_name) {
    SceUID sfd = sceIoOpen(full_path, SCE_O_RDONLY, 0);
    if (sfd < 0)
        return 0;

    if (zw->count >= zw->cap) {
        int ncap = zw->cap ? zw->cap * 2 : 32;
        ZipRec *nr = (ZipRec *)realloc(zw->recs, (size_t)ncap * sizeof(ZipRec));
        if (!nr) { sceIoClose(sfd); return 0; }
        zw->recs = nr;
        zw->cap  = ncap;
    }

    ZipRec *rec = &zw->recs[zw->count];
    memset(rec, 0, sizeof(*rec));
    sceClibSnprintf(rec->name, sizeof(rec->name), "%s", rel_name);
    rec->name_len  = (uint16_t)strlen(rec->name);
    rec->local_off = zw->cur_off;
    rec->dos_time  = zw->dos_time;
    rec->dos_date  = zw->dos_date;

    /* Write placeholder Local File Header (30 bytes + name) */
    uint8_t lfh[30];
    memset(lfh, 0, sizeof(lfh));
    put_le32(lfh + 0,  0x04034B50U);
    put_le16(lfh + 4,  20);     /* version needed */
    put_le16(lfh + 6,  0x0800); /* UTF-8 */
    put_le16(lfh + 8,  8);      /* DEFLATE */
    put_le16(lfh + 10, rec->dos_time);
    put_le16(lfh + 12, rec->dos_date);
    put_le16(lfh + 26, rec->name_len);
    put_le16(lfh + 28, 0);

    if (!zw_write_all(zw->fd, lfh, 30) || !zw_write_all(zw->fd, rec->name, rec->name_len)) {
        sceIoClose(sfd);
        return 0;
    }
    zw->cur_off += 30 + rec->name_len;

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        sceIoClose(sfd);
        return 0;
    }

    uLong crc = crc32(0L, Z_NULL, 0);
    uint32_t uncomp = 0;
    uint32_t comp   = 0;
    int ok = 1;
    int eof = 0;

    while (!eof && ok) {
        if (vcs_pfs_cancelled()) { ok=0; break; }
        int r = sceIoRead(sfd, zw->in_buf, 16384);
        if (r < 0) { ok = 0; break; }
        if (r == 0) {
            eof = 1;
        } else {
            if ((uint32_t)r > VCS_MAX_BYTES - zw->unpacked) { ok = 0; break; }
            zw->unpacked += (uint32_t)r;
            crc = crc32(crc, zw->in_buf, (uInt)r);
            uncomp += (uint32_t)r;
        }
        zs.next_in  = zw->in_buf;
        zs.avail_in = (uInt)r;

        int flush = eof ? Z_FINISH : Z_NO_FLUSH;
        for (;;) {
            zs.next_out  = zw->out_buf;
            zs.avail_out = 16384;
            int zrc = deflate(&zs, flush);
            if (zrc == Z_STREAM_ERROR) { ok = 0; break; }
            uint32_t have = 16384U - zs.avail_out;
            if (have > 0) {
                if ((uint64_t)zw->cur_off + comp + have > VCS_MAX_BYTES || !zw_write_all(zw->fd, zw->out_buf, have)) { ok = 0; break; }
                comp += have;
            }
            if (zrc == Z_STREAM_END) break;
            if (zs.avail_out > 0 && zs.avail_in == 0) break;
        }
    }

    deflateEnd(&zs);
    sceIoClose(sfd);
    if (!ok) return 0;

    zw->cur_off += comp;
    rec->method      = 8;
    rec->crc         = (uint32_t)crc;
    rec->comp_size   = comp;
    rec->uncomp_size = uncomp;

    /* Seek back to patch CRC + sizes in Local File Header */
    put_le32(lfh + 14, rec->crc);
    put_le32(lfh + 18, rec->comp_size);
    put_le32(lfh + 22, rec->uncomp_size);
    if (sceIoLseek(zw->fd, (SceOff)rec->local_off, SCE_SEEK_SET) < 0 ||
        !zw_write_all(zw->fd, lfh, 30) ||
        sceIoLseek(zw->fd, (SceOff)zw->cur_off, SCE_SEEK_SET) < 0) {
        return 0;
    }

    zw->count++;
    zw->files++;
    return 1;
}

static int zw_add_dir(ZipWriter *zw, const char *rel_dir) {
    char dname[256];
    int nlen = sceClibSnprintf(dname, sizeof(dname), "%s/", rel_dir);
    if (nlen <= 1 || (size_t)nlen >= sizeof(dname)) return 0;

    if (zw->count >= zw->cap) {
        int nc = zw->cap ? zw->cap * 2 : 32;
        ZipRec *nr = (ZipRec *)realloc(zw->recs, (size_t)nc * sizeof(ZipRec));
        if (!nr) return 0;
        zw->recs = nr;
        zw->cap  = nc;
    }

    ZipRec *rec = &zw->recs[zw->count];
    memset(rec, 0, sizeof(*rec));
    memcpy(rec->name, dname, (size_t)nlen);
    rec->name[nlen] = '\0';
    rec->name_len   = (uint16_t)nlen;
    rec->method     = 0; /* STORE for directory entry */
    rec->local_off  = zw->cur_off;
    rec->dos_time   = zw->dos_time;
    rec->dos_date   = zw->dos_date;

    uint8_t lfh[30];
    memset(lfh, 0, sizeof(lfh));
    put_le32(lfh + 0,  0x04034B50U);
    put_le16(lfh + 4,  20);
    put_le16(lfh + 6,  0x0800);
    put_le16(lfh + 8,  0); /* STORE */
    put_le16(lfh + 10, rec->dos_time);
    put_le16(lfh + 12, rec->dos_date);
    put_le16(lfh + 26, rec->name_len);
    if (!zw_write_all(zw->fd, lfh, 30) || !zw_write_all(zw->fd, rec->name, rec->name_len))
        return 0;

    zw->cur_off += 30U + rec->name_len;
    zw->count++;
    return 1;
}

static int zw_walk_dir(ZipWriter *zw, const char *base_dir, const char *rel_dir, int depth) {
    if (depth > VCS_MAX_DEPTH) return 0;
    char full[384];
    if (rel_dir[0]) sceClibSnprintf(full, sizeof(full), "%s/%s", base_dir, rel_dir);
    else            sceClibSnprintf(full, sizeof(full), "%s", base_dir);

    SceUID dfd = sceIoDopen(full);
    if (dfd < 0) return 0;

    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    int dr;
    while ((dr = sceIoDread(dfd, &ent)) > 0) {
        if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0) {
            memset(&ent, 0, sizeof(ent));
            continue;
        }
        char child_rel[320];
        if (rel_dir[0]) sceClibSnprintf(child_rel, sizeof(child_rel), "%s/%s", rel_dir, ent.d_name);
        else            sceClibSnprintf(child_rel, sizeof(child_rel), "%s", ent.d_name);

        if (!vcs_valid_entry(child_rel) || zw->count >= (int)(VCS_MAX_CD_BYTES / 46) ||
            (SCE_S_ISDIR(ent.d_stat.st_mode) && strlen(child_rel) >= VCS_MAX_NAME)) {
            sceIoDclose(dfd);
            return 0;
        }
        if (should_skip_rel(child_rel)) {
            memset(&ent, 0, sizeof(ent));
            continue;
        }

        char child_full[384];
        sceClibSnprintf(child_full, sizeof(child_full), "%s/%s", base_dir, child_rel);
        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            if (strcmp(child_rel, "sce_sys") != 0) {
                if (!zw_add_dir(zw, child_rel)) {
                    sceIoDclose(dfd);
                    return 0;
                }
            }
            if (!zw_walk_dir(zw, base_dir, child_rel, depth + 1)) {
                sceIoDclose(dfd);
                return 0;
            }
        } else {
            if (!zw_add_file(zw, child_full, child_rel)) {
                sceIoDclose(dfd);
                return 0;
            }
        }
        memset(&ent, 0, sizeof(ent));
    }
    return sceIoDclose(dfd) >= 0 && dr == 0;
}

static int zw_finish(ZipWriter *zw) {
    uint32_t cd_off = zw->cur_off;
    uint32_t cd_sz  = 0;
    for (int i = 0; i < zw->count; i++) {
        const ZipRec *r = &zw->recs[i];
        if (cd_sz + 46U + r->name_len > VCS_MAX_CD_BYTES ||
            cd_off + cd_sz + 46U + r->name_len + 22U > VCS_MAX_BYTES) return 0;
        uint8_t cd[46];
        memset(cd, 0, sizeof(cd));
        put_le32(cd + 0,  0x02014B50U);
        put_le16(cd + 4,  20);
        put_le16(cd + 6,  20);
        put_le16(cd + 8,  0x0800);
        put_le16(cd + 10, r->method);
        put_le16(cd + 12, r->dos_time);
        put_le16(cd + 14, r->dos_date);
        put_le32(cd + 16, r->crc);
        put_le32(cd + 20, r->comp_size);
        put_le32(cd + 24, r->uncomp_size);
        put_le16(cd + 28, r->name_len);
        put_le32(cd + 42, r->local_off);
        if (!zw_write_all(zw->fd, cd, 46) || !zw_write_all(zw->fd, r->name, r->name_len))
            return 0;
        cd_sz += 46 + r->name_len;
    }

    uint8_t eocd[22];
    memset(eocd, 0, sizeof(eocd));
    put_le32(eocd + 0,  0x06054B50U);
    put_le16(eocd + 8,  (uint16_t)zw->count);
    put_le16(eocd + 10, (uint16_t)zw->count);
    put_le32(eocd + 12, cd_sz);
    put_le32(eocd + 16, cd_off);
    if (!zw_write_all(zw->fd, eocd, 22))
        return 0;
    zw->cur_off += cd_sz + 22;
    return 1;
}

int vcs_pfs_pack_save_to_zip(const char *title_id,
                             const char *dest_zip_path,
                             uint64_t *out_zip_size,
                             char out_sha256[65],
                             int *out_file_count,
                             char *err_buf,
                             size_t err_cap) {
    if (vcs_pfs_ensure_ready(err_buf, err_cap) < 0)
        return 0;

    char save_dir[256];
    sceClibSnprintf(save_dir, sizeof(save_dir), "ux0:user/00/savedata/%s", title_id);
    if (!path_exists(save_dir)) {
        sceClibSnprintf(err_buf, err_cap, "本机未找到 %s 的存档目录", title_id);
        return 0;
    }

    char mp[16];
    if (mount_pfs_savedata(title_id, mp) < 0) {
        sceClibSnprintf(err_buf, err_cap, "PFS 解密挂载失败，请确认游戏未在后台运行");
        return 0;
    }

    sceIoRemove(dest_zip_path);
    SceUID zfd = sceIoOpen(dest_zip_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (zfd < 0) {
        sceAppMgrUmount(mp);
        sceClibSnprintf(err_buf, err_cap, "无法创建临时压缩包");
        return 0;
    }

    SceDateTime dt;
    sceRtcGetCurrentClockLocalTime(&dt);
    uint16_t dos_time = (uint16_t)(((dt.hour & 0x1F) << 11) | ((dt.minute & 0x3F) << 5) | ((dt.second >> 1) & 0x1F));
    uint16_t dos_date = (uint16_t)((((dt.year >= 1980 ? dt.year - 1980 : 0) & 0x7F) << 9) | ((dt.month & 0x0F) << 5) | (dt.day & 0x1F));

    ZipWriter zw;
    memset(&zw, 0, sizeof(zw));
    zw.fd       = zfd;
    zw.dos_time = dos_time;
    zw.dos_date = dos_date;
    zw.in_buf   = (uint8_t *)malloc(16384);
    zw.out_buf  = (uint8_t *)malloc(16384);

    int ok = (zw.in_buf && zw.out_buf) ? 1 : 0;
    if (ok) ok = zw_walk_dir(&zw, mp, "", 0);
    if (ok && zw.files == 0) {
        ok = 0;
        sceClibSnprintf(err_buf, err_cap, "存档目录内没有可备份的有效文件");
    }
    if (ok) ok = zw_finish(&zw);

    int fcount = zw.files;
    uint32_t zsz = zw.cur_off;
    free(zw.in_buf);
    free(zw.out_buf);
    free(zw.recs);
    if (sceIoClose(zfd) < 0) ok = 0;
    if (sceAppMgrUmount(mp) < 0) ok = 0;

    if (!ok) {
        if (vcs_pfs_cancelled()) snprintf(err_buf,err_cap,"已取消打包");
        sceIoRemove(dest_zip_path);
        if (!err_buf[0]) sceClibSnprintf(err_buf, err_cap, "打包失败，请检查读写、路径长度及 128 MiB 限制");
        return 0;
    }

    if (out_zip_size)   *out_zip_size = zsz;
    if (out_file_count) *out_file_count = fcount;
    if (out_sha256) {
        if (!vcs_sha256_file(dest_zip_path, out_sha256)) {
            sceClibSnprintf(err_buf, err_cap, "计算 SHA-256 失败");
            return 0;
        }
    }
    return 1;
}

/* ==================== Streaming PKZIP Extractor + Local Rollback Backup ==================== */

int vcs_list_local_backups(const char *title_id, VcsLocalBackupItem *out_items, int max_items) {
    char bdir[256];
    sceClibSnprintf(bdir, sizeof(bdir), "ux0:data/VitaCloudSave/local_backup/%s", title_id);
    SceUID dfd = sceIoDopen(bdir);
    if (dfd < 0) return 0;

    int count = 0;
    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(dfd, &ent) > 0) {
        size_t nlen = strlen(ent.d_name);
        if (!SCE_S_ISDIR(ent.d_stat.st_mode) && nlen > 4 && !strcmp(ent.d_name + nlen - 4, ".zip") &&
            nlen < sizeof(out_items[0].filename) && strlen(bdir) + nlen + 2 <= sizeof(out_items[0].full_path)) {
            int slot = vcs_backup_slot(out_items, sizeof(*out_items), &count, max_items, ent.d_name);
            if (slot >= 0) {
                VcsLocalBackupItem *item = &out_items[slot];
                memcpy(item->filename, ent.d_name, nlen + 1);
                sceClibSnprintf(item->full_path, sizeof(item->full_path), "%s/%s", bdir, ent.d_name);
                item->size = (uint64_t)ent.d_stat.st_size;
            }
        }
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(dfd);
    return count;
}

static int unique_cd(const uint8_t *cd, unsigned entries) {
    VcsPath *paths = calloc(entries,sizeof(*paths));
    if (!paths) return 0;
    unsigned pos=0;
    int ok=1;
    for (unsigned i=0; i<entries; ++i) {
        unsigned len=get_le16(cd+pos+28);
        if (!vcs_insert_path(paths,i,(const char *)cd+pos+46,len)) { ok=0; break; }
        pos+=46+len+get_le16(cd+pos+30)+get_le16(cd+pos+32);
    }
    free(paths);
    return ok;
}

int vcs_pfs_restore_save_from_zip(const char *title_id,
                                  const char *src_zip_path,
                                  int make_local_backup,
                                  int *out_restored_files,
                                  char *err_buf,
                                  size_t err_cap) {
    if (vcs_pfs_ensure_ready(err_buf, err_cap) < 0)
        return 0;

    char save_dir[256];
    sceClibSnprintf(save_dir, sizeof(save_dir), "ux0:user/00/savedata/%s", title_id);
    if (!path_exists(save_dir)) {
        sceClibSnprintf(err_buf, err_cap, "本机尚未创建 %s 存档容器，请先启动一次游戏后再下载", title_id);
        return 0;
    }

    /* 1. Open ZIP and strictly pre-validate EOCD + Central Directory BEFORE touching local save */
    SceUID zfd = sceIoOpen(src_zip_path, SCE_O_RDONLY, 0);
    if (zfd < 0) {
        sceClibSnprintf(err_buf, err_cap, "无法打开已下载的存档压缩包");
        return 0;
    }
    SceOff fsize = sceIoLseek(zfd, 0, SCE_SEEK_END);
    if (fsize < 22 || fsize > VCS_MAX_BYTES) {
        sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "存档压缩包大小异常");
        return 0;
    }

    uint32_t tail_sz = (fsize > 65558) ? 65558U : (uint32_t)fsize;
    uint8_t *tail = (uint8_t *)malloc(tail_sz);
    if (!tail) {
        sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "内存不足");
        return 0;
    }
    sceIoLseek(zfd, fsize - (SceOff)tail_sz, SCE_SEEK_SET);
    int tr = sceIoRead(zfd, tail, tail_sz);
    int eocd_pos = -1;
    if (tr == (int)tail_sz) {
        for (int i = (int)tail_sz - 22; i >= 0; i--) {
            if (get_le32(tail + i) == 0x06054B50U) {
                uint16_t clen = get_le16(tail + i + 20);
                if ((uint32_t)i + 22U + (uint32_t)clen == tail_sz) {
                    eocd_pos = i;
                    break;
                }
            }
        }
    }
    if (eocd_pos < 0) {
        free(tail);
        sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "无效的 ZIP 格式（未找到完整 EOCD）");
        return 0;
    }

    uint16_t num_entries = get_le16(tail + eocd_pos + 10);
    uint32_t cd_size     = get_le32(tail + eocd_pos + 12);
    uint32_t cd_offset   = get_le32(tail + eocd_pos + 16);
    free(tail);

    if (num_entries == 0 || num_entries == 0xFFFFU ||
        cd_size == 0xFFFFFFFFU || cd_offset == 0xFFFFFFFFU ||
        cd_size > VCS_MAX_CD_BYTES ||
        (SceOff)cd_offset + (SceOff)cd_size > fsize) {
        sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "ZIP 中央目录异常或不支持 ZIP64");
        return 0;
    }

    uint8_t *cd = (uint8_t *)malloc(cd_size);
    if (!cd) {
        sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "内存不足");
        return 0;
    }
    sceIoLseek(zfd, (SceOff)cd_offset, SCE_SEEK_SET);
    if (sceIoRead(zfd, cd, cd_size) != (int)cd_size) {
        free(cd);
        sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "读取 ZIP 目录失败");
        return 0;
    }

    /* Pre-validate every Central Directory entry before backing up or clearing local save */
    uint32_t vpos = 0;
    int valid_files = 0;
    uint64_t total_uncomp = 0;
    for (uint16_t idx = 0; idx < num_entries; idx++) {
        if (vpos + 46U > cd_size || get_le32(cd + vpos) != 0x02014B50U) {
            free(cd); sceIoClose(zfd);
            sceClibSnprintf(err_buf, err_cap, "ZIP 目录损坏（条目截断）");
            return 0;
        }
        uint16_t method    = get_le16(cd + vpos + 10);
        uint32_t comp_sz   = get_le32(cd + vpos + 20);
        uint32_t uncomp_sz = get_le32(cd + vpos + 24);
        uint16_t name_len  = get_le16(cd + vpos + 28);
        uint16_t extra_len = get_le16(cd + vpos + 30);
        uint16_t comm_len  = get_le16(cd + vpos + 32);
        uint32_t lfh_off   = get_le32(cd + vpos + 42);
        if (vpos + 46U + (uint32_t)name_len + (uint32_t)extra_len + (uint32_t)comm_len > cd_size ||
            name_len > VCS_MAX_NAME || comp_sz == 0xFFFFFFFFU || uncomp_sz == 0xFFFFFFFFU ||
            (SceOff)lfh_off + 30 > fsize || (SceOff)lfh_off + 30 + (SceOff)comp_sz > fsize) {
            free(cd); sceIoClose(zfd);
            sceClibSnprintf(err_buf, err_cap, "ZIP 条目边界校验失败");
            return 0;
        }
        char name[256];
        memcpy(name, cd + vpos + 46, name_len);
        name[name_len] = '\0';
        if (strlen(name) != name_len || !vcs_valid_entry(name) ||
            (method == 0 && comp_sz != uncomp_sz)) {
            free(cd); sceIoClose(zfd);
            sceClibSnprintf(err_buf, err_cap, "ZIP 条目名称或长度无效");
            return 0;
        }
        vpos += 46U + (uint32_t)name_len + (uint32_t)extra_len + (uint32_t)comm_len;
        if (name_len > 0 && name[name_len - 1] != '/' && !should_skip_rel(name)) {
            if (method != 0 && method != 8) {
                free(cd); sceIoClose(zfd);
                sceClibSnprintf(err_buf, err_cap, "不支持的 ZIP 压缩方式 (%u)", (unsigned)method);
                return 0;
            }
            total_uncomp += uncomp_sz;
            if (total_uncomp > VCS_MAX_BYTES) {
                free(cd); sceIoClose(zfd);
                sceClibSnprintf(err_buf, err_cap, "ZIP 解压后体积超过安全上限");
                return 0;
            }
            valid_files++;
        }
    }
    if (!unique_cd(cd,num_entries)) {
        free(cd); sceIoClose(zfd);
        snprintf(err_buf,err_cap,"ZIP 存在重复或冲突路径，或内存不足");
        return 0;
    }
    if (valid_files == 0) {
        free(cd); sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "压缩包中不包含可恢复的有效存档文件");
        return 0;
    }

    uint8_t *in_buf  = (uint8_t *)malloc(16384);
    uint8_t *out_buf = (uint8_t *)malloc(16384);
    if (!in_buf || !out_buf) {
        free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "内存不足");
        return 0;
    }

    /* 1b. Pass 1: Full dry-run inflate & CRC32 verification BEFORE touching local save! */
    {
        uint32_t dpos = 0;
        for (uint16_t idx = 0; idx < num_entries && dpos + 46 <= cd_size; idx++) {
            if (vcs_pfs_cancelled()) {
                free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
                snprintf(err_buf,err_cap,"已取消预检，原存档未改动"); return 0;
            }
            uint16_t method     = get_le16(cd + dpos + 10);
            uint32_t exp_crc    = get_le32(cd + dpos + 16);
            uint32_t comp_sz    = get_le32(cd + dpos + 20);
            uint32_t exp_uncomp = get_le32(cd + dpos + 24);
            uint16_t name_len   = get_le16(cd + dpos + 28);
            uint16_t extra_len  = get_le16(cd + dpos + 30);
            uint16_t comm_len   = get_le16(cd + dpos + 32);
            uint32_t lfh_off    = get_le32(cd + dpos + 42);
            char name[256];
            memcpy(name, cd + dpos + 46, name_len);
            name[name_len] = '\0';
            dpos += 46U + name_len + extra_len + comm_len;

            if (name_len == 0 || name[name_len - 1] == '/' || should_skip_rel(name))
                continue;

            uint8_t lfh[30];
            if (sceIoLseek(zfd, (SceOff)lfh_off, SCE_SEEK_SET) < 0 || sceIoRead(zfd, lfh, 30) != 30 ||
                get_le32(lfh) != 0x04034B50U) {
                free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
                sceClibSnprintf(err_buf, err_cap, "ZIP 预检失败（本地头损坏）: %s", name);
                return 0;
            }
            uint32_t data_off = lfh_off + 30U + get_le16(lfh + 26) + get_le16(lfh + 28);
            if ((SceOff)data_off + (SceOff)comp_sz > fsize ||
                sceIoLseek(zfd, (SceOff)data_off, SCE_SEEK_SET) < 0) {
                free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
                sceClibSnprintf(err_buf, err_cap, "ZIP 预检失败（数据越界）: %s", name);
                return 0;
            }

            uLong crc = crc32(0L, Z_NULL, 0);
            uint32_t out_written = 0;
            int vok = 1;
            if (method == 0) {
                uint32_t rem = comp_sz;
                while (rem > 0) {
                    if (vcs_pfs_cancelled()) { vok=0; break; }
                    uint32_t chunk = (rem > 16384U) ? 16384U : rem;
                    if (sceIoRead(zfd, in_buf, chunk) != (int)chunk) { vok = 0; break; }
                    crc = crc32(crc, in_buf, chunk);
                    out_written += chunk;
                    rem -= chunk;
                }
            } else {
                z_stream zs;
                memset(&zs, 0, sizeof(zs));
                if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
                    vok = 0;
                } else {
                    uint32_t rem = comp_sz;
                    int zrc = Z_OK;
                    while (vok && zrc != Z_STREAM_END) {
                        if (vcs_pfs_cancelled()) { vok=0; break; }
                        if (zs.avail_in == 0) {
                            if (rem == 0) { vok = 0; break; }
                            uint32_t chunk = (rem > 16384U) ? 16384U : rem;
                            int r = sceIoRead(zfd, in_buf, chunk);
                            if (r <= 0) { vok = 0; break; }
                            zs.next_in  = in_buf;
                            zs.avail_in = (uInt)r;
                            rem -= (uint32_t)r;
                        }
                        zs.next_out  = out_buf;
                        zs.avail_out = 16384;
                        zrc = inflate(&zs, Z_NO_FLUSH);
                        if (zrc != Z_OK && zrc != Z_STREAM_END) { vok = 0; break; }
                        uint32_t have = 16384U - zs.avail_out;
                        if (have > 0) {
                            if (out_written + have > exp_uncomp) { vok = 0; break; }
                            crc = crc32(crc, out_buf, have);
                            out_written += have;
                        }
                    }
                    inflateEnd(&zs);
                }
            }
            if (!vok || out_written != exp_uncomp || (uint32_t)crc != exp_crc) {
                free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
                if (vcs_pfs_cancelled()) snprintf(err_buf,err_cap,"已取消预检，原存档未改动");
                else sceClibSnprintf(err_buf, err_cap, "ZIP 完整性预检失败（CRC/解压损坏，未动本机存档）: %s", name);
                return 0;
            }
        }
    }

    /* -1 is verification only, 0 is the nested rollback, 1 is a user restore. */
    if (make_local_backup < 0) {
        free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
        return 1;
    }
    int prior_recovery = recovery_pending(title_id);
    if (prior_recovery < 0 && make_local_backup) {
        free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
        snprintf(err_buf,err_cap,"无法读取恢复标记，请检查存储卡");
        return 0;
    }
    /* 2. Mandatory pre-restore local rollback backup (keep newest 3) */
    char rollback_zip[320];
    rollback_zip[0] = '\0';
    if (make_local_backup) {
        char bdir[256], bak_err[128];
        sceClibSnprintf(bdir, sizeof(bdir), "ux0:data/VitaCloudSave/local_backup/%s", title_id);
        int dir_ok = mkdir_recursive(bdir);
        SceDateTime dt;
        sceRtcGetCurrentClockLocalTime(&dt);
        sceClibSnprintf(rollback_zip, sizeof(rollback_zip), "%s/pre_restore_%04d%02d%02d_%02d%02d%02d.zip",
                        bdir, dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
        bak_err[0] = '\0';
        int bcnt = 0;
        if (!dir_ok || path_exists(rollback_zip)) {
            free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
            sceClibSnprintf(err_buf, err_cap, "备份目录不可用或同名备份已存在，请稍后重试");
            return 0;
        }
        if (!vcs_pfs_pack_save_to_zip(title_id, rollback_zip, NULL, NULL, &bcnt, bak_err, sizeof(bak_err))) {
            /* Allow proceeding ONLY when local save container is brand-new/empty; otherwise abort! */
            rollback_zip[0] = '\0';
            if (strstr(bak_err, "没有可备份") == NULL) {
                free(in_buf); free(out_buf); free(cd);
                sceIoClose(zfd);
                sceClibSnprintf(err_buf, err_cap, "覆盖前自动备份本机存档失败，已中止覆盖：%s", bak_err);
                return 0;
            }
        }
    }

    if (rollback_zip[0] && !vcs_pfs_restore_save_from_zip(title_id, rollback_zip, -1, NULL, err_buf, err_cap)) {
        free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
        sceIoRemove(rollback_zip);
        snprintf(err_buf, err_cap, "%s",vcs_pfs_cancelled() ? "已取消，原存档未改动" : "本机备份回读校验失败，未覆盖存档");
        return 0;
    }

    /* 3. Mount target savedata via PFS 0x3ED */
    char mp[16];
    if (mount_pfs_savedata(title_id, mp) < 0) {
        free(in_buf); free(out_buf); free(cd);
        sceIoClose(zfd);
        sceClibSnprintf(err_buf, err_cap, "PFS 写入挂载失败，请确认游戏未在后台运行");
        return 0;
    }

    int own_marker = make_local_backup && !prior_recovery;
    if (vcs_is_game_running(title_id) != 0 ||
        (own_marker && !recovery_begin(title_id, rollback_zip))) {
        sceAppMgrUmount(mp);
        free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
        snprintf(err_buf, err_cap, "游戏状态改变或无法记录恢复进度，已中止");
        return 0;
    }
    if (make_local_backup && !vcs_commit_begin()) {
        if (own_marker) recovery_finish(title_id);
        sceAppMgrUmount(mp);
        free(in_buf); free(out_buf); free(cd); sceIoClose(zfd);
        snprintf(err_buf,err_cap,"已取消恢复，原存档未改动");
        return 0;
    }
    int ok = clear_save_dir(mp, 0);
    if (!ok) sceClibSnprintf(err_buf, err_cap, "清理旧存档失败");
    int restored = 0;
    uint32_t pos = 0;

    for (uint16_t idx = 0; ok && idx < num_entries && pos + 46 <= cd_size; idx++) {
        if (get_le32(cd + pos) != 0x02014B50U) { ok = 0; break; }
        uint16_t method    = get_le16(cd + pos + 10);
        uint32_t exp_crc   = get_le32(cd + pos + 16);
        uint32_t comp_sz   = get_le32(cd + pos + 20);
        uint32_t exp_uncomp = get_le32(cd + pos + 24);
        uint16_t name_len  = get_le16(cd + pos + 28);
        uint16_t extra_len = get_le16(cd + pos + 30);
        uint16_t comm_len  = get_le16(cd + pos + 32);
        uint32_t lfh_off   = get_le32(cd + pos + 42);

        char name[256];
        memcpy(name, cd + pos + 46, name_len);
        name[name_len] = '\0';
        pos += 46 + name_len + extra_len + comm_len;

        if (name_len == 0 || should_skip_rel(name))
            continue;

        /* Create explicit directory entries (matches app engine) */
        if (name[name_len - 1] == '/') {
            char dpath[384];
            if ((size_t)sceClibSnprintf(dpath, sizeof(dpath), "%s/%s", mp, name) < sizeof(dpath)) {
                size_t dl = strlen(dpath);
                if (dl > 0 && dpath[dl - 1] == '/') dpath[dl - 1] = '\0';
                ok = mkdir_recursive(dpath);
            } else ok = 0;
            continue;
        }

        /* Read Local File Header to find exact compressed data start */
        uint8_t lfh[30];
        if (sceIoLseek(zfd, (SceOff)lfh_off, SCE_SEEK_SET) < 0 || sceIoRead(zfd, lfh, 30) != 30 ||
            get_le32(lfh) != 0x04034B50U) {
            ok = 0;
            break;
        }
        uint32_t data_off = lfh_off + 30 + get_le16(lfh + 26) + get_le16(lfh + 28);
        if ((SceOff)data_off + (SceOff)comp_sz > fsize) { ok = 0; break; }
        if (sceIoLseek(zfd, (SceOff)data_off, SCE_SEEK_SET) < 0) { ok = 0; break; }

        /* Ensure parent directory inside savedata0: exists */
        char dst_full[384];
        if ((size_t)sceClibSnprintf(dst_full, sizeof(dst_full), "%s/%s", mp, name) >= sizeof(dst_full)) {
            ok = 0;
            break;
        }
        char *slash = strrchr(dst_full, '/');
        if (slash && slash > dst_full + strlen(mp)) {
            *slash = '\0';
            if (!mkdir_recursive(dst_full)) { ok = 0; break; }
            *slash = '/';
        }

        SceUID ofd = sceIoOpen(dst_full, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
        if (ofd < 0) {
            sceClibSnprintf(err_buf, err_cap, "写入存档文件失败: %s", name);
            ok = 0;
            break;
        }

        uLong crc = crc32(0L, Z_NULL, 0);
        uint32_t out_written = 0;
        if (method == 0) {
            /* STORE */
            uint32_t rem = comp_sz;
            while (rem > 0) {
                uint32_t chunk = (rem > 16384U) ? 16384U : rem;
                int r = sceIoRead(zfd, in_buf, chunk);
                if (r != (int)chunk || sceIoWrite(ofd, in_buf, chunk) != (int)chunk) { ok = 0; break; }
                crc = crc32(crc, in_buf, chunk);
                out_written += chunk;
                rem -= chunk;
            }
        } else if (method == 8) {
            /* DEFLATE with strict uncompressed size cap */
            z_stream zs;
            memset(&zs, 0, sizeof(zs));
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
                ok = 0;
            } else {
                uint32_t rem = comp_sz;
                int zrc = Z_OK;
                while (ok && zrc != Z_STREAM_END) {
                    if (zs.avail_in == 0) {
                        if (rem == 0) { ok = 0; break; }
                        uint32_t chunk = (rem > 16384U) ? 16384U : rem;
                        int r = sceIoRead(zfd, in_buf, chunk);
                        if (r <= 0) { ok = 0; break; }
                        zs.next_in  = in_buf;
                        zs.avail_in = (uInt)r;
                        rem -= (uint32_t)r;
                    }
                    zs.next_out  = out_buf;
                    zs.avail_out = 16384;
                    zrc = inflate(&zs, Z_NO_FLUSH);
                    if (zrc != Z_OK && zrc != Z_STREAM_END) { ok = 0; break; }
                    uint32_t have = 16384U - zs.avail_out;
                    if (have > 0) {
                        if (out_written + have > exp_uncomp) { ok = 0; break; }
                        if (sceIoWrite(ofd, out_buf, have) != (int)have) { ok = 0; break; }
                        crc = crc32(crc, out_buf, have);
                        out_written += have;
                    }
                }
                inflateEnd(&zs);
            }
        } else {
            sceClibSnprintf(err_buf, err_cap, "不支持的 ZIP 压缩方式 (%u)", (unsigned)method);
            ok = 0;
        }

        if (sceIoClose(ofd) < 0) ok = 0;
        if (ok && (out_written != exp_uncomp || (uint32_t)crc != exp_crc)) {
            sceClibSnprintf(err_buf, err_cap, "解压校验失败 (大小或 CRC 不匹配): %s", name);
            ok = 0;
        }
        if (ok) restored++;
    }

    free(in_buf);
    free(out_buf);
    free(cd);
    sceIoClose(zfd);
    if (sceAppMgrUmount(mp) < 0) ok = 0;

    if (!ok) {
        char primary_err[128];
        sceClibSnprintf(primary_err, sizeof(primary_err), "%s", err_buf[0] ? err_buf : "写入存档文件失败");
        /* Automatic rollback from pre-restore backup, verifying rollback outcome */
        if (rollback_zip[0]) {
            char rb_err[128];
            rb_err[0] = '\0';
            int rb_ok = vcs_pfs_restore_save_from_zip(title_id, rollback_zip, 0, NULL, rb_err, sizeof(rb_err));
            if (rb_ok) {
                if (own_marker) recovery_finish(title_id);
                sceClibSnprintf(err_buf, err_cap, "%s（已自动回滚原存档）", primary_err);
            } else {
                sceClibSnprintf(err_buf, err_cap, "%s；且自动回滚失败(%s)，请手动从本机备份恢复",
                                primary_err, rb_err[0] ? rb_err : "未知错误");
            }
        } else {
            sceClibSnprintf(err_buf, err_cap, "%s", primary_err);
        }
        return 0;
    }
    if (make_local_backup && !recovery_finish(title_id)) {
        snprintf(err_buf, err_cap, "存档已写入，但未能清除恢复标记，请核对备份");
        return 0;
    }
    if (!prior_recovery && rollback_zip[0]) rotate_auto(title_id, rollback_zip);
    if (out_restored_files) *out_restored_files = restored;
    return 1;
}

/* ==================== Running Game Check & Close (SceShell) ==================== */

int vcs_is_game_running(const char *title_id) {
    return vcs_running_state(title_id, ui_log);
}

int vcs_close_running_game(const char *title_id) {
    int state = vcs_is_game_running(title_id);
    if (state <= 0) return state;
    if (sceAppMgrDestroyAppByName(title_id) < 0) return -1;
    for (int i = 0; i < 40; ++i) {
        sceKernelDelayThread(100000);
        if (vcs_is_game_running(title_id) == 0) return 0;
    }
    return -1;
}
