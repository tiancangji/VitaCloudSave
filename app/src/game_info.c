#include "game_info.h"
#include "config.h"

#include <psp2/appmgr.h>
#include "../../modules/game_state.h"
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/rtc.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t version;
    uint32_t key_table_start;
    uint32_t data_table_start;
    uint32_t tables_entries;
} SfoHeader;

typedef struct __attribute__((packed)) {
    uint16_t key_offset;
    uint16_t data_fmt;
    uint32_t data_len;
    uint32_t data_max_len;
    uint32_t data_offset;
} SfoEntry;

static int is_nonempty_text(const char *s) {
    if (!s)
        return 0;
    while (*s) {
        if ((unsigned char)*s > 0x20)
            return 1;
        s++;
    }
    return 0;
}

static int sfo_read_title(const char *sfo_path, char *out_title, size_t out_cap) {
    FILE *f = fopen(sfo_path, "rb");
    if (!f)
        return 0;

    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    if (fsize < (long)sizeof(SfoHeader) || fsize > 256 * 1024) {
        fclose(f);
        return 0;
    }
    fseek(f, 0, SEEK_SET);

    uint8_t *buf = (uint8_t *)malloc((size_t)fsize);
    if (!buf) {
        fclose(f);
        return 0;
    }
    if (fread(buf, 1, (size_t)fsize, f) != (size_t)fsize) {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);

    const SfoHeader *hdr = (const SfoHeader *)buf;
    if (hdr->magic != 0x46535000U || hdr->tables_entries > 512 ||
        sizeof(SfoHeader) + (size_t)hdr->tables_entries * sizeof(SfoEntry) > (size_t)fsize ||
        hdr->key_table_start >= (uint32_t)fsize || hdr->data_table_start >= (uint32_t)fsize) {
        free(buf);
        return 0;
    }

    const SfoEntry *entries = (const SfoEntry *)(buf + sizeof(SfoHeader));
    char title_buf[128] = {0};
    char stitle_buf[128] = {0};
    char title00_buf[128] = {0};
    char savetitle_buf[128] = {0};

    for (uint32_t i = 0; i < hdr->tables_entries; i++) {
        uint32_t kpos = hdr->key_table_start + entries[i].key_offset;
        uint32_t dpos = hdr->data_table_start + entries[i].data_offset;
        if (kpos >= (uint32_t)fsize || dpos >= (uint32_t)fsize)
            continue;
        uint32_t max_klen = (uint32_t)fsize - kpos;
        const char *key = (const char *)(buf + kpos);
        if (strnlen(key, max_klen) >= max_klen)
            continue;
        uint32_t dlen = entries[i].data_len;
        if (dlen > (uint32_t)fsize - dpos)
            dlen = (uint32_t)fsize - dpos;
        if (dlen == 0)
            continue;

        char *dst = NULL;
        if (strcmp(key, "TITLE") == 0) dst = title_buf;
        else if (strcmp(key, "STITLE") == 0) dst = stitle_buf;
        else if (strcmp(key, "TITLE_00") == 0) dst = title00_buf;
        else if (strcmp(key, "SAVEDATA_TITLE") == 0) dst = savetitle_buf;

        if (dst && dst[0] == '\0') {
            size_t n = dlen < 127 ? dlen : 127;
            memcpy(dst, buf + dpos, n);
            dst[n] = '\0';
        }
    }

    free(buf);

    const char *chosen = NULL;
    if (is_nonempty_text(title_buf))          chosen = title_buf;
    else if (is_nonempty_text(stitle_buf))    chosen = stitle_buf;
    else if (is_nonempty_text(title00_buf))   chosen = title00_buf;
    else if (is_nonempty_text(savetitle_buf)) chosen = savetitle_buf;

    if (!chosen)
        return 0;

    snprintf(out_title, out_cap, "%s", chosen);
    for (char *p = out_title; *p; p++) {
        if (*p == '\r' || *p == '\n')
            *p = ' ';
    }
    return 1;
}

static int file_exists(const char *path) {
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

/* Keep comparisons in UTC. Apply the console time zone only for display. */
static time_t sce_datetime_to_time_t(const SceDateTime *dt) {
    time_t result=0;
    return sceRtcGetTime_t(dt,&result)>=0 ? result : 0;
}

static void walk_dir_stats(const char *dir, uint64_t *total_size, int *file_count, time_t *max_mtime, int depth) {
    if (depth > 10)
        return;
    SceUID dfd = sceIoDopen(dir);
    if (dfd < 0)
        return;

    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(dfd, &ent) > 0) {
        if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0)
            continue;

        char child[512];
        snprintf(child, sizeof(child), "%s/%s", dir, ent.d_name);

        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            if (strcmp(ent.d_name, "sce_pfs") == 0)
                continue;
            walk_dir_stats(child, total_size, file_count, max_mtime, depth + 1);
        } else {
            if (!strcmp(ent.d_name,"param.sfo") || strcmp(ent.d_name, "keystone") == 0 || strcmp(ent.d_name, "sealedkey") == 0)
                continue;
            *total_size += (uint64_t)ent.d_stat.st_size;
            (*file_count)++;
            time_t mt = sce_datetime_to_time_t(&ent.d_stat.st_mtime);
            if (mt > *max_mtime)
                *max_mtime = mt;
        }
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(dfd);
}

int vcs_is_title_running(const char *title_id) {
    return vcs_running_state(title_id, vcs_log);
}

void vcs_refresh_game_local_stats(VcsGameInfo *info) {
    info->has_local_save = 0;
    info->local_size = 0;
    info->local_file_count = 0;
    info->local_mtime = 0;
    info->is_running = vcs_is_title_running(info->title_id);

    SceIoStat st;
    if (sceIoGetstat(info->save_path, &st) < 0 || !SCE_S_ISDIR(st.st_mode))
        return;

    info->has_local_save = 1;
    info->local_mtime = sce_datetime_to_time_t(&st.st_mtime);
    walk_dir_stats(info->save_path, &info->local_size, &info->local_file_count, &info->local_mtime, 0);
}

void vcs_load_game_info(const char *title_id, VcsGameInfo *out) {
    memset(out, 0, sizeof(*out));
    snprintf(out->title_id, sizeof(out->title_id), "%s", title_id);
    snprintf(out->save_path, sizeof(out->save_path), "ux0:user/00/savedata/%s", title_id);

    /* Resolve game display title from param.sfo */
    char sfo_candidates[5][256];
    snprintf(sfo_candidates[0], sizeof(sfo_candidates[0]), "ux0:rePatch/%s/sce_sys/param.sfo", title_id);
    snprintf(sfo_candidates[1], sizeof(sfo_candidates[1]), "ux0:patch/%s/sce_sys/param.sfo", title_id);
    snprintf(sfo_candidates[2], sizeof(sfo_candidates[2]), "ux0:app/%s/sce_sys/param.sfo", title_id);
    snprintf(sfo_candidates[3], sizeof(sfo_candidates[3]), "ux0:appmeta/%s/param.sfo", title_id);
    snprintf(sfo_candidates[4], sizeof(sfo_candidates[4]), "ux0:user/00/savedata/%s/sce_sys/param.sfo", title_id);

    int got_title = 0;
    for (int i = 0; i < 5; i++) {
        if (sfo_read_title(sfo_candidates[i], out->title, sizeof(out->title))) {
            got_title = 1;
            break;
        }
    }
    if (!got_title) {
        char app_dir[128];
        snprintf(app_dir, sizeof(app_dir), "ux0:app/%s", title_id);
        if (!file_exists(app_dir))
            snprintf(out->title, sizeof(out->title), "[未安装/已卸载游戏] %s", title_id);
        else
            snprintf(out->title, sizeof(out->title), "%s", title_id);
    }

    /* Resolve game icon (PS Vita stores LiveArea icons on ur0:appmeta/<TITLEID>/icon0.png) */
    char icon_candidates[4][256];
    snprintf(icon_candidates[0], sizeof(icon_candidates[0]), "ur0:appmeta/%s/icon0.png", title_id);
    snprintf(icon_candidates[1], sizeof(icon_candidates[1]), "ux0:appmeta/%s/icon0.png", title_id);
    snprintf(icon_candidates[2], sizeof(icon_candidates[2]), "ux0:app/%s/sce_sys/icon0.png", title_id);
    snprintf(icon_candidates[3], sizeof(icon_candidates[3]), "ux0:user/00/savedata/%s/sce_sys/icon0.png", title_id);

    for (int i = 0; i < 4; i++) {
        if (file_exists(icon_candidates[i])) {
            snprintf(out->icon_path, sizeof(out->icon_path), "%.*s", (int)sizeof(out->icon_path) - 1, icon_candidates[i]);
            break;
        }
    }

    vcs_refresh_game_local_stats(out);
}

static int is_valid_title_id(const char *name) {
    if (strlen(name) != 9)
        return 0;
    if (strcmp(name, VCS_TITLE_ID) == 0)
        return 0;
    for (int i = 0; i < 9; i++) {
        if (!isalnum((unsigned char)name[i]))
            return 0;
    }
    return 1;
}

static int cmp_game_mtime_desc(const void *a, const void *b) {
    const VcsGameInfo *ga = (const VcsGameInfo *)a;
    const VcsGameInfo *gb = (const VcsGameInfo *)b;
    if (gb->local_mtime > ga->local_mtime)
        return 1;
    if (gb->local_mtime < ga->local_mtime)
        return -1;
    return strcmp(ga->title_id, gb->title_id);
}

int vcs_scan_savedata_games(VcsGameInfo *list, int max_count) {
    SceUID dfd = sceIoDopen("ux0:user/00/savedata");
    if (dfd < 0)
        return 0;

    int count = 0;
    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(dfd, &ent) > 0) {
        if (SCE_S_ISDIR(ent.d_stat.st_mode) && is_valid_title_id(ent.d_name)) {
            if (count>=max_count) { ++count; break; }
            vcs_load_game_info(ent.d_name, &list[count]);
            count++;
        }
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(dfd);

    if (count > 1)
        qsort(list, (size_t)(count>max_count ? max_count : count), sizeof(VcsGameInfo), cmp_game_mtime_desc);

    return count;
}
