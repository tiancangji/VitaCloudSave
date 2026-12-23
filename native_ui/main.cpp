#include "../modules/log_limit.h"
#include <psp2/appmgr.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/rtc.h>
#include <paf.h>
#include <common_gui_dialog.h>

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "native_shared.h"
#include "session.h"
#include "../modules/operation.h"
#include "pfs_zip.h"
#include "rco_patch.h"
#include "tls_webdav.h"
#include "../modules/history_time.h"

/* Verified RCO Page & Widget IDHashes from /vs0:/vsh/online_storage/online_storage_plugin.rco */
#define RCO_PATH                 "vs0:vsh/online_storage/online_storage_plugin.rco"
#define PAGE_BG                  0x9573096EU
#define PAGE_MAIN                0x8E7551ECU
#define PAGE_LIST                0x7E7AB560U

/* Page 2 (Main Online Storage Overlay) widgets */
#define W_HEADER_TITLE           0x395BEEE6U
#define W_BTN_CLOSE              0x2D1E0809U

#define W_CLOUD_TITLE            0xABFC805FU
#define W_CLOUD_DATE             0x7209E8F8U
#define W_CLOUD_SIZE             0xDB0304CEU
#define W_CLOUD_INFO_BTN         0x7549C5EDU

#define W_BTN_UPLOAD             0x53CF2F9FU
#define W_BTN_DOWNLOAD           0x48C25C7CU

#define W_LOCAL_TITLE            0x2C43CD7FU
#define W_LOCAL_DATE             0x2C8F2D5DU
#define W_LOCAL_SIZE             0x12CA1B18U
#define W_LOCAL_INFO_BTN         0x1AA8DA28U

#define W_AUTO_UPLOAD_TEXT       0x22233024U
#define W_AUTO_UPLOAD_HELP       0x686B2169U
#define W_AUTO_UPLOAD_CHECK      0x517B522EU

/* Page 3 (List Page for History / Local Backups) widgets */
#define W_LIST_TITLE             0x377CAD88U
#define W_LIST_VIEW              0x088F1D0DU
#define W_LIST_BACK_BTN          0x81FC913CU
#define STYLE_LIST_ROW_BTN       0x06F0B1F3U
#define STYLE_TITLE_TEXT         0xB71C0E5AU
#define STYLE_SUB_TEXT           0x56FF838CU

/* C++ runtime overrides using ScePafStdc heap */
void *operator new(size_t size) { return sce_paf_malloc(size ? size : 1); }
void *operator new[](size_t size) { return sce_paf_malloc(size ? size : 1); }
void operator delete(void *ptr) noexcept { if (ptr) sce_paf_free(ptr); }
void operator delete(void *ptr, size_t) noexcept { if (ptr) sce_paf_free(ptr); }
void operator delete[](void *ptr) noexcept { if (ptr) sce_paf_free(ptr); }
void operator delete[](void *ptr, size_t) noexcept { if (ptr) sce_paf_free(ptr); }

extern "C" void __cxa_pure_virtual() {}

typedef enum {
    ACT_NONE = 0,
    ACT_UPLOAD,
    ACT_DOWNLOAD_LATEST,
    ACT_RESTORE_CLOUD_HIST,
    ACT_RESTORE_LOCAL_BAK
} WorkerAction;

static VcsNativeLaunchArg  g_arg;
static VcsDavConfig        g_cfg;
static int                 g_cfg_ready = 0;

static paf::Plugin        *g_plugin = NULL;
static paf::ui::Scene     *g_page_bg = NULL;
static paf::ui::Scene     *g_page_main = NULL;
static paf::ui::Scene     *g_page_list = NULL;

static int                 g_dialog_slot = -1;
static volatile int        g_closing = 0;
static volatile int g_committing;
static volatile int        g_busy = 0;
static volatile int        g_cancel_flag = 0;
static volatile int        g_status_thread_running = 0;
static volatile int        g_worker_thread_running = 0;
static volatile uint32_t   g_task_gen = 0;
static volatile int        g_prog_cb_pending = 0;
static SceKernelLwMutexWork g_ui_mtx;
static int                 g_ui_mtx_inited = 0;

extern "C" void ui_lock()   { if (g_ui_mtx_inited) sceKernelLockLwMutex(&g_ui_mtx, 1, NULL); }
extern "C" void ui_unlock() { if (g_ui_mtx_inited) sceKernelUnlockLwMutex(&g_ui_mtx, 1); }

static VcsSession g_session = {};
static VcsNativeLaunchArg g_next;
static bool g_pad_locked, g_touch_locked;
typedef paf::common::MainThreadCallList::Function MainFn;
static void register_main_cb(MainFn fn) { paf::common::MainThreadCallList::Register(fn, NULL); }
static void unregister_main_cb(MainFn fn) { paf::common::MainThreadCallList::Unregister(fn, NULL); }

/* Pending confirm action */
static WorkerAction        g_pending_action = ACT_NONE;
static int                 g_pending_close_game = 0;
static int                 g_pending_index = -1;
static int                 g_list_is_cloud = 1;

/* Local & Cloud summary state */
static char                g_game_title[128];
static uint64_t            g_local_size = 0;
static int                 g_local_files = 0;
static char                g_local_date[48];

static VcsDavRemoteInfo    g_cloud_info;
static VcsDavHistoryItem   g_cloud_hist[VCS_DAV_MAX_HISTORY];
static int                 g_cloud_hist_count = 0;
static int                 g_cloud_fetched = 0;
static char                g_cloud_err[160];

static VcsLocalBackupItem  g_local_baks[VCS_MAX_LOCAL_BACKUPS];
static int                 g_local_bak_count = 0;

/* Live progress & result handoff from worker -> PAF main thread (protected by g_ui_mtx) */
static float               g_prog_val = 0.0f;
static uint32_t            g_prog_gen = 0;
static char                g_prog_text[160];
static int                 g_worker_ok = 0;
static char                g_worker_title[96];
static char                g_worker_msg[256];

extern "C" void ui_log(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = sceClibVsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n > (int)sizeof(buf) - 2) n = (int)sizeof(buf) - 2;
    buf[n++] = '\n';

    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/VitaCloudSave", 0777);
    vcs_rotate_log(VCS_NATIVE_LOG, VCS_NATIVE_LOG ".1");
    SceUID fd = sceIoOpen(VCS_NATIVE_LOG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    if (fd >= 0) {
        sceIoWrite(fd, buf, (SceSize)n);
        sceIoClose(fd);
    }
}

extern "C" void vcs_shim_stats(int *, int *, int *);
extern "C" void vcs_sample_memory(const char *stage) {
    SceKernelFreeMemorySizeInfo info = {};
    info.size = sizeof(info);
    int rc = sceKernelGetFreeMemorySize(&info);
    int blocks, peak, mutexes;
    vcs_shim_stats(&blocks, &peak, &mutexes);
    ui_log("[ui:memory] %s rc=%d user=%d cdram=%d phy=%d blocks=%d peak=%d mutexes=%d",
           stage, rc, info.size_user, info.size_cdram, info.size_phycont, blocks, peak, mutexes);
}

static paf::wstring utf8_to_wstr(const char *src) {
    wchar_t tmp[384];
    size_t out = 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    while (*p && out + 1 < 384) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((*p & 0x1F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((*p & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            p += 4;
        } else {
            p++;
            continue;
        }
        if (cp <= 0xFFFF) tmp[out++] = (wchar_t)cp;
    }
    tmp[out] = 0;
    return paf::wstring(tmp);
}

static void set_widget_text(paf::ui::Widget *root, uint32_t hash, const char *utf8) {
    if (!root) return;
    paf::ui::Widget *w = root->FindChild(paf::IDParam(hash));
    if (w) {
        paf::wstring ws = utf8_to_wstr(utf8);
        w->SetString(ws);
    }
}

static void hide_widget(paf::ui::Widget *root, uint32_t hash) {
    if (!root) return;
    paf::ui::Widget *w = root->FindChild(paf::IDParam(hash));
    if (w) {
        w->Hide();
        w->SetShowAlpha(0.0f);
    }
}

/* Tint Sony official Page 1 / Page 3 background plane to PlayStation Plus royal blue (#053388) */
static void tint_bg_plane(paf::ui::Scene *page, const char *tag) {
    if (!page) return;
    int cnt = page->GetChildrenNum();
    paf::math::v4 ps_blue(0.02f, 0.20f, 0.53f, 1.0f);
    for (int i = 0; i < cnt; i++) {
        paf::ui::Widget *ch = page->GetChild(i);
        if (!ch) continue;
        const char *tname = ch->GetTypeName();
        if (tname && strcmp(tname, "plane") == 0) {
            ui_log("[ui] tint_bg(%s): found plane idx=%d w=%p", tag, i, (void *)ch);
            ch->SetColor(ps_blue);
            break; /* Only tint the first background <plane>, never the content plane */
        }
    }
}

static void fmt_size(uint64_t bytes, char *out, SceSize cap) {
    if (bytes >= 1024ULL * 1024ULL) {
        uint32_t mb_int = (uint32_t)(bytes / (1024ULL * 1024ULL));
        uint32_t mb_dec = (uint32_t)(((bytes % (1024ULL * 1024ULL)) * 100ULL) / (1024ULL * 1024ULL));
        sceClibSnprintf(out, cap, "%u.%02u MB", mb_int, mb_dec);
    } else if (bytes >= 1024ULL) {
        sceClibSnprintf(out, cap, "%u KB", (unsigned)(bytes / 1024ULL));
    } else {
        sceClibSnprintf(out, cap, "%u B", (unsigned)bytes);
    }
}

static void fmt_timestamp(int64_t ts, char *out, SceSize cap) {
    if (!g_cloud_info.utc) {
        sceClibSnprintf(out,cap,"旧版时区未知");
        return;
    }
    if (ts <= 0) {
        sceClibSnprintf(out, cap, "未知时间");
        return;
    }
    SceDateTime dt;
    memset(&dt, 0, sizeof(dt));
    SceRtcTick u,l;
    if (sceRtcSetTime_t(&dt, (time_t)ts) >= 0 && dt.year >= 2000 &&
        sceRtcGetTick(&dt,&u)>=0 && sceRtcConvertUtcToLocalTime(&u,&l)>=0 &&
        sceRtcSetTick(&dt,&l)>=0) {
        sceClibSnprintf(out, cap, "%04d/%02d/%02d %02d:%02d",
                        dt.year, dt.month, dt.day, dt.hour, dt.minute);
    } else {
        sceClibSnprintf(out, cap, "未知时间");
    }
}

static void fmt_cloud_snapshot(const VcsSnapshot *item,char *out,SceSize cap) {
    char when[64],size[32];
    vcs_history_time(item,when,sizeof(when));
    fmt_size(item->size,size,sizeof(size));
    sceClibSnprintf(out,cap,"%s   (%s)",when,size);
}

/* Local recovery filenames already use the console's local clock. */
static void fmt_snap_name(const char *fn, uint64_t sz, char *out, SceSize cap) {
    const char *p = fn;
    if (strncmp(p, "pre_restore_", 12) == 0) p += 12;
    char szs[32];
    fmt_size(sz, szs, sizeof(szs));
    if (strlen(p) >= 15 && p[8] == '_') {
        sceClibSnprintf(out, cap, "%.4s/%.2s/%.2s %.2s:%.2s:%.2s   (%s)",
                        p, p + 4, p + 6, p + 9, p + 11, p + 13, szs);
    } else {
        sceClibSnprintf(out, cap, "%s   (%s)", fn, szs);
    }
}

/* ==================== Local Save & Title Scanner ==================== */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint32_t version;
    uint32_t key_table_start;
    uint32_t data_table_start;
    uint32_t tables_entries;
} SfoHdr;

typedef struct __attribute__((packed)) {
    uint16_t key_offset;
    uint16_t data_fmt;
    uint32_t data_len;
    uint32_t data_max_len;
    uint32_t data_offset;
} SfoEnt;

static int read_sfo_title(const char *path, char *out, SceSize cap) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return 0;
    uint8_t *buf = (uint8_t *)sce_paf_malloc(32768);
    if (!buf) { sceIoClose(fd); return 0; }
    int fsize = sceIoRead(fd, buf, 32768);
    sceIoClose(fd);
    if (fsize < (int)sizeof(SfoHdr)) { sce_paf_free(buf); return 0; }

    const SfoHdr *hdr = (const SfoHdr *)buf;
    if (hdr->magic != 0x46535000U || hdr->tables_entries > 256 ||
        sizeof(SfoHdr) + (size_t)hdr->tables_entries * sizeof(SfoEnt) > (size_t)fsize ||
        hdr->key_table_start >= (uint32_t)fsize || hdr->data_table_start >= (uint32_t)fsize) {
        sce_paf_free(buf);
        return 0;
    }
    const SfoEnt *ents = (const SfoEnt *)(buf + sizeof(SfoHdr));
    int ok = 0;
    for (uint32_t i = 0; i < hdr->tables_entries; i++) {
        uint32_t kp = hdr->key_table_start + ents[i].key_offset;
        uint32_t dp = hdr->data_table_start + ents[i].data_offset;
        if (kp >= (uint32_t)fsize || dp >= (uint32_t)fsize) continue;
        uint32_t max_klen = (uint32_t)fsize - kp;
        const char *k = (const char *)(buf + kp);
        if (sceClibStrnlen(k, max_klen) >= max_klen) continue; /* missing NUL */
        uint32_t avail_d = (uint32_t)fsize - dp;
        uint32_t dlen = ents[i].data_len < avail_d ? ents[i].data_len : avail_d;
        if ((strcmp(k, "TITLE") == 0 || strcmp(k, "STITLE") == 0) && dlen > 1) {
            const char *val = (const char *)(buf + dp);
            if ((unsigned char)val[0] > 0x20) {
                SceSize n = dlen < cap - 1 ? dlen : cap - 1;
                memcpy(out, val, n);
                out[n] = '\0';
                for (char *c = out; *c; c++) {
                    if (*c == '\r' || *c == '\n') *c = ' ';
                }
                ok = 1;
                if (strcmp(k, "TITLE") == 0) break;
            }
        }
    }
    sce_paf_free(buf);
    return ok;
}

static void walk_local_stats(const char *dir, uint64_t *sz, int *cnt, SceRtcTick *latest_utc_tick, int depth) {
    if (depth > 6) return;
    SceUID dfd = sceIoDopen(dir);
    if (dfd < 0) return;
    SceIoDirent ent;
    memset(&ent, 0, sizeof(ent));
    while (sceIoDread(dfd, &ent) > 0) {
        if (strcmp(ent.d_name, ".") == 0 || strcmp(ent.d_name, "..") == 0) {
            memset(&ent, 0, sizeof(ent));
            continue;
        }
        char child[320];
        sceClibSnprintf(child, sizeof(child), "%s/%s", dir, ent.d_name);
        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            if (strcmp(ent.d_name, "sce_pfs") != 0)
                walk_local_stats(child, sz, cnt, latest_utc_tick, depth + 1);
        } else {
            if (strcmp(ent.d_name,"param.sfo") && strcmp(ent.d_name, "keystone") != 0 && strcmp(ent.d_name, "sealedkey") != 0) {
                *sz += (uint64_t)ent.d_stat.st_size;
                (*cnt)++;
                SceRtcTick tk;
                tk.tick = 0;
                if (sceRtcGetTick(&ent.d_stat.st_mtime, &tk) >= 0 && tk.tick > latest_utc_tick->tick) {
                    *latest_utc_tick = tk;
                }
            }
        }
        memset(&ent, 0, sizeof(ent));
    }
    sceIoDclose(dfd);
}

static void load_local_game_summary(const char *tid) {
    sceClibSnprintf(g_game_title, sizeof(g_game_title), "%s", tid);
    char sfo[256];
    const char *fmts[4] = {
        "ux0:rePatch/%s/sce_sys/param.sfo",
        "ux0:patch/%s/sce_sys/param.sfo",
        "ux0:app/%s/sce_sys/param.sfo",
        "ux0:user/00/savedata/%s/sce_sys/param.sfo"
    };
    for (int i = 0; i < 4; i++) {
        sceClibSnprintf(sfo, sizeof(sfo), fmts[i], tid);
        if (read_sfo_title(sfo, g_game_title, sizeof(g_game_title))) break;
    }

    char save_dir[256];
    sceClibSnprintf(save_dir, sizeof(save_dir), "ux0:user/00/savedata/%s", tid);
    g_local_size  = 0;
    g_local_files = 0;
    SceRtcTick latest_utc_tick;
    latest_utc_tick.tick = 0;
    walk_local_stats(save_dir, &g_local_size, &g_local_files, &latest_utc_tick, 0);

    if (latest_utc_tick.tick > 0) {
        SceRtcTick local_tick;
        SceDateTime local_dt;
        memset(&local_dt, 0, sizeof(local_dt));
        if (sceRtcConvertUtcToLocalTime(&latest_utc_tick, &local_tick) >= 0 &&
            sceRtcSetTick(&local_dt, &local_tick) >= 0) {
            sceClibSnprintf(g_local_date, sizeof(g_local_date), "%04d/%02d/%02d %02d:%02d",
                            local_dt.year, local_dt.month, local_dt.day, local_dt.hour, local_dt.minute);
        } else if (sceRtcSetTick(&local_dt, &latest_utc_tick) >= 0) {
            sceClibSnprintf(g_local_date, sizeof(g_local_date), "%04d/%02d/%02d %02d:%02d",
                            local_dt.year, local_dt.month, local_dt.day, local_dt.hour, local_dt.minute);
        } else {
            g_local_date[0] = '\0';
        }
    } else {
        g_local_date[0] = '\0';
    }
    g_local_bak_count = vcs_list_local_backups(tid, g_local_baks, VCS_MAX_LOCAL_BACKUPS);
}

/* ==================== UI Refresh Helpers (Main Thread Only) ==================== */

static void refresh_local_row_ui() {
    if (!g_page_main || g_closing) return;
    int pending = vcs_restore_pending(g_arg.title_id);
    if (pending) {
        set_widget_text(g_page_main, W_LOCAL_TITLE, g_game_title);
        set_widget_text(g_page_main, W_LOCAL_DATE, pending < 0 ? "无法读取恢复标记，请检查存储卡" : "上次恢复未完成，请核对本机备份");
        set_widget_text(g_page_main, W_LOCAL_SIZE, "暂不能上传");
        return;
    }
    if (g_local_files > 0) {
        char lsz[48], lsub[128];
        fmt_size(g_local_size, lsz, sizeof(lsz));
        sceClibSnprintf(lsub, sizeof(lsub), "%s   %s", g_local_date, lsz);
        set_widget_text(g_page_main, W_LOCAL_TITLE, g_game_title);
        set_widget_text(g_page_main, W_LOCAL_DATE,  lsub);
        set_widget_text(g_page_main, W_LOCAL_SIZE,  "");
    } else {
        set_widget_text(g_page_main, W_LOCAL_TITLE, "");
        set_widget_text(g_page_main, W_LOCAL_DATE,  "");
        set_widget_text(g_page_main, W_LOCAL_SIZE,  "本机暂无保存数据");
    }
}

static void refresh_cloud_row_ui() {
    if (!g_page_main || g_closing) return;
    if (!g_cfg_ready) {
        set_widget_text(g_page_main, W_CLOUD_TITLE, "");
        set_widget_text(g_page_main, W_CLOUD_DATE,  "");
        set_widget_text(g_page_main, W_CLOUD_SIZE,  "请在应用内检查 HTTPS 地址和账号");
        return;
    }
    if (!g_cloud_fetched) {
        set_widget_text(g_page_main, W_CLOUD_TITLE, g_game_title);
        set_widget_text(g_page_main, W_CLOUD_DATE,  "正在连接 WebDAV...");
        set_widget_text(g_page_main, W_CLOUD_SIZE,  "");
        return;
    }
    if (g_cloud_err[0]) {
        set_widget_text(g_page_main, W_CLOUD_TITLE, g_game_title);
        set_widget_text(g_page_main, W_CLOUD_DATE,  g_cloud_err);
        set_widget_text(g_page_main, W_CLOUD_SIZE,  "");
        return;
    }
    if (g_cloud_info.exists) {
        char cdate[64], csz[48], csub[160];
        fmt_timestamp(g_cloud_info.updated_at, cdate, sizeof(cdate));
        fmt_size(g_cloud_info.size, csz, sizeof(csz));
        if (g_cloud_hist_count < 0)
            sceClibSnprintf(csub,sizeof(csub),"%s   %s  (历史查询失败)",cdate,csz);
        else if (g_cloud_hist_count > 0)
            sceClibSnprintf(csub, sizeof(csub), "%s   %s  (%d 份历史)", cdate, csz, g_cloud_hist_count);
        else
            sceClibSnprintf(csub, sizeof(csub), "%s   %s", cdate, csz);
        set_widget_text(g_page_main, W_CLOUD_TITLE, g_game_title);
        set_widget_text(g_page_main, W_CLOUD_DATE,  csub);
        set_widget_text(g_page_main, W_CLOUD_SIZE,  "");
    } else {
        set_widget_text(g_page_main, W_CLOUD_TITLE, "");
        set_widget_text(g_page_main, W_CLOUD_DATE,  "");
        set_widget_text(g_page_main, W_CLOUD_SIZE,  "WebDAV暂无保存数据");
    }
}

/* Only one TLS request owner at a time. A query never uses the live
 * overlay's config, result buffers or cancellation flag. */
struct StatusJob {
    unsigned generation;
    char title_id[16];
    VcsDavConfig cfg;
    volatile int cancel;
    VcsDavRemoteInfo info;
    VcsDavHistoryItem history[VCS_DAV_MAX_HISTORY];
    int count;
    char error[160];
};
static StatusJob g_query;
static void start_query();
static void on_query_done(void *) {
    unregister_main_cb(on_query_done);
    __sync_synchronize();
    g_status_thread_running = 0;
    if (g_session.phase == VCS_IDLE || g_closing || !g_page_main) {
        vcs_sample_memory("query stopped");
        return;
    }
    if (g_query.generation != g_session.generation || g_query.cancel) {
        start_query();
        return;
    }
    g_cloud_info = g_query.info;
    g_cloud_hist_count = g_query.count;
    memcpy(g_cloud_hist, g_query.history, sizeof(g_cloud_hist));
    memcpy(g_cloud_err, g_query.error, sizeof(g_cloud_err));
    g_cloud_fetched = 1;
    refresh_cloud_row_ui();
}

static void on_main_update_progress(void *ud) {
    (void)ud;
    unregister_main_cb(on_main_update_progress);
    __sync_lock_release(&g_prog_cb_pending);

    if (g_dialog_slot >= 0 && !g_closing && g_busy) {
        float snap_val = 0.0f;
        uint32_t snap_gen = 0;
        char snap_txt[160];
        ui_lock();
        snap_val = g_prog_val;
        snap_gen = g_prog_gen;
        sceClibSnprintf(snap_txt, sizeof(snap_txt), "%s", g_prog_text);
        ui_unlock();

        if (snap_gen == g_task_gen) {
            if (g_committing) {
                auto *cancel = sce::CommonGuiDialog::Dialog::GetWidget(g_dialog_slot, sce::CommonGuiDialog::REGISTER_ID_BUTTON_1);
                if (cancel) { cancel->SetActivate(false); cancel->SetShowAlpha(0.0f); }
            }
            paf::ui::Widget *bar = sce::CommonGuiDialog::Dialog::GetWidget(g_dialog_slot, sce::CommonGuiDialog::REGISTER_ID_PROGRESSBAR);
            if (bar) {
                paf::ui::ProgressBar *pb = (paf::ui::ProgressBar *)bar;
                pb->paf::ui::ProgressBar::SetValue(snap_val * 100.0f);
            }
            paf::ui::Widget *msg = sce::CommonGuiDialog::Dialog::GetWidget(g_dialog_slot, sce::CommonGuiDialog::REGISTER_ID_TEXT_MESSAGE_1);
            if (msg && snap_txt[0]) {
                paf::wstring ws = utf8_to_wstr(snap_txt);
                msg->SetString(ws);
            }
        }
    }
}

static void on_ok_dialog_cb(int32_t slot, sce::CommonGuiDialog::DIALOG_CB type, void *userdata) {
    (void)type; (void)userdata;
    sce::CommonGuiDialog::Dialog::Close(slot);
    g_dialog_slot = -1;
}

static void on_main_worker_finished(void *ud) {
    (void)ud;
    unregister_main_cb(on_main_worker_finished);
    __sync_synchronize();
    if (g_dialog_slot >= 0) {
        sce::CommonGuiDialog::Dialog::Close(g_dialog_slot);
        g_dialog_slot = -1;
    }
    g_busy = 0;
    if (!g_closing) {
        refresh_local_row_ui();
        refresh_cloud_row_ui();
    }

    if (!g_closing && g_plugin) {
        char tbuf[96], mbuf[256];
        ui_lock();
        sceClibSnprintf(tbuf, sizeof(tbuf), "%s", g_worker_title);
        sceClibSnprintf(mbuf, sizeof(mbuf), "%s", g_worker_msg);
        ui_unlock();
        paf::wstring title = utf8_to_wstr(tbuf);
        paf::wstring msg   = utf8_to_wstr(mbuf);
        g_dialog_slot = sce::CommonGuiDialog::Dialog::Show(
            g_plugin, &title, &msg, &sce::CommonGuiDialog::Param::s_dialogOk, on_ok_dialog_cb, NULL);
    }
}

/* ==================== Background Threads ==================== */

static int cloud_status_thread(SceSize args, void *argp) {
    (void)args; (void)argp;

    // Let rapid open/close gestures finish before allocating a TLS session.
    for (int i = 0; i < 16 && !g_query.cancel; ++i) sceKernelDelayThread(25000);
    if (!g_query.cancel) {
        int ok = vcs_dav_fetch_status(&g_query.cfg, g_query.title_id, &g_query.info,
                                      g_query.history, VCS_DAV_MAX_HISTORY, &g_query.count,
                                      &g_query.cancel, g_query.error, sizeof(g_query.error));
        ui_log("[ui:dav] gen=%u fetch=%d history=%d cancel=%d",
               g_query.generation, ok, g_query.count, g_query.cancel);
    }
    __sync_synchronize();
    register_main_cb(on_query_done);
    return sceKernelExitDeleteThread(0);
}

static void start_query() {
    if (!g_cfg_ready || g_status_thread_running || g_closing || !g_page_main) return;
    memset(&g_query, 0, sizeof(g_query));
    g_query.generation = g_session.generation;
    g_query.cfg = g_cfg;
    memcpy(g_query.title_id, g_arg.title_id, sizeof(g_query.title_id));
    SceUID th = sceKernelCreateThread("vcs_cloud_stat", cloud_status_thread, 0x10000100, 0x14000, 0, 0, NULL);
    g_status_thread_running = 1;
    if (th >= 0 && sceKernelStartThread(th, 0, NULL) >= 0) return;
    if (th >= 0) sceKernelDeleteThread(th);
    g_status_thread_running = 0;
    g_cloud_hist_count = -1;
    g_cloud_fetched = 1;
    sceClibSnprintf(g_cloud_err, sizeof(g_cloud_err), "无法启动云端查询，请重新打开");
    refresh_cloud_row_ui();
}

static void worker_prog_cb(float frac, const char *stage, void *ud) {
    (void)ud;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    ui_lock();
    g_prog_val = frac;
    g_prog_gen = g_task_gen;
    if (stage && stage[0])
        sceClibSnprintf(g_prog_text, sizeof(g_prog_text), "%s (%d%%)", stage, (int)(frac * 100.0f));
    ui_unlock();
    if (__sync_lock_test_and_set(&g_prog_cb_pending, 1) == 0) {
        register_main_cb(on_main_update_progress);
    }
}

extern "C" int vcs_pfs_cancelled(void) { return g_cancel_flag && !g_committing; }
extern "C" int vcs_commit_begin(void) {
    ui_lock();
    int ok = !g_cancel_flag;
    if (ok) g_committing = 1;
    ui_unlock();
    if (ok) worker_prog_cb(0.96f,"正在写入存档，请勿关机",NULL);
    return ok;
}

static void run_sync() {
    g_worker_ok = 0;
    ui_lock();
    g_worker_msg[0] = '\0';
    ui_unlock();

    char err[200];
    err[0] = '\0';

    if (g_cancel_flag) {
        sceClibSnprintf(g_worker_title,sizeof(g_worker_title),"已取消");
        return;
    }
    if (g_pending_close_game) {
        worker_prog_cb(0.05f, "正在结束运行中的游戏...", NULL);
        if (vcs_close_running_game(g_arg.title_id) < 0) {
            sceClibSnprintf(g_worker_title, sizeof(g_worker_title), "已中止同步");
            sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "无法确认游戏已关闭，请手动关闭后重试。");
            return;
        }
    }

    if (g_pending_action == ACT_UPLOAD) {
        sceClibSnprintf(g_worker_title, sizeof(g_worker_title), "上传保存数据");
        const char *tmp_zip = "ux0:data/VitaCloudSave/tmp_native_up.zip";
        worker_prog_cb(0.10f, "正在解密并打包本机存档...", NULL);

        uint64_t zsz = 0;
        int fcnt = 0;
        char sha[65];
        sha[0] = '\0';
        if (!vcs_pfs_pack_save_to_zip(g_arg.title_id, tmp_zip, &zsz, sha, &fcnt, err, sizeof(err))) {
            sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "上传失败：\n%s", err);
        } else if (g_cancel_flag) {
            sceIoRemove(tmp_zip);
            sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "已取消上传。");
        } else {
            int ok = vcs_dav_upload_save(&g_cfg, g_arg.title_id, g_game_title,
                                         tmp_zip, &g_cloud_info, zsz, sha, fcnt,
                                         worker_prog_cb, NULL, &g_cancel_flag,
                                         err, sizeof(err));
            sceIoRemove(tmp_zip);
            if (ok) {
                g_worker_ok = 1;
                char szs[32];
                fmt_size(zsz, szs, sizeof(szs));
                sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg),
                                "上传完成！\n已备份 %d 个解密存档文件（%s）至 WebDAV，并自动归档历史快照。",
                                fcnt, szs);
                if (ok == 2) sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "%s", err);
                /* Refresh cloud info */
                g_cloud_err[0] = '\0';
                vcs_dav_fetch_status(&g_cfg, g_arg.title_id, &g_cloud_info,
                                     g_cloud_hist, VCS_DAV_MAX_HISTORY, &g_cloud_hist_count,
                                     &g_cancel_flag, g_cloud_err, sizeof(g_cloud_err));
                g_cloud_fetched = 1;
            } else {
                /* MOVE may have committed even if its response was lost. */
                memset(&g_cloud_info,0,sizeof(g_cloud_info));
                g_cloud_hist_count=-1;
                sceClibSnprintf(g_cloud_err,sizeof(g_cloud_err),"上传未确认，请重新打开核对");
                sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "上传失败：\n%s", err);
            }
        }
    } else if (g_pending_action == ACT_DOWNLOAD_LATEST || g_pending_action == ACT_RESTORE_CLOUD_HIST) {
        sceClibSnprintf(g_worker_title, sizeof(g_worker_title), "下载保存数据");
        const char *tmp_zip = "ux0:data/VitaCloudSave/tmp_native_dl.zip";
        char rel[224];
        const char *exp_sha = NULL;
        if (g_pending_action == ACT_DOWNLOAD_LATEST) {
            sceClibSnprintf(rel, sizeof(rel), "%s", g_cloud_info.latest_path);
            exp_sha = g_cloud_info.sha256[0] ? g_cloud_info.sha256 : NULL;
        } else {
            sceClibSnprintf(rel, sizeof(rel), "%s", g_cloud_hist[g_pending_index].rel_path);
        }

        worker_prog_cb(0.10f, "正在连接 WebDAV下载存档...", NULL);
        if (!vcs_dav_download_file(&g_cfg, rel, tmp_zip, exp_sha,
                                   worker_prog_cb, NULL, &g_cancel_flag,
                                   err, sizeof(err))) {
            sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "下载失败：\n%s", err);
        } else if (g_cancel_flag) {
            sceIoRemove(tmp_zip);
            sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "已取消下载。");
        } else {
            worker_prog_cb(0.92f, "正在预检并备份本机存档...", NULL);
            int restored = 0;
            int ok = vcs_pfs_restore_save_from_zip(g_arg.title_id, tmp_zip, 1, &restored, err, sizeof(err));
            sceIoRemove(tmp_zip);
            if (ok) {
                g_worker_ok = 1;
                load_local_game_summary(g_arg.title_id);
                sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg),
                                "下载并恢复完成！\n已写入 %d 个存档文件，已完成写入检查。",
                                restored);
            } else {
                sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "恢复失败：\n%s", err);
            }
        }
    } else if (g_pending_action == ACT_RESTORE_LOCAL_BAK) {
        sceClibSnprintf(g_worker_title, sizeof(g_worker_title), "恢复本机备份");
        worker_prog_cb(0.40f, "正在预检本机备份...", NULL);
        int restored = 0;
        int ok = vcs_pfs_restore_save_from_zip(g_arg.title_id, g_local_baks[g_pending_index].full_path,
                                               1, &restored, err, sizeof(err));
        if (ok) {
            g_worker_ok = 1;
            load_local_game_summary(g_arg.title_id);
            sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg),
                            "回滚恢复完成！\n已恢复 %d 个存档文件。", restored);
        } else {
            sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "回滚恢复失败：\n%s", err);
        }
    }

}

static int sync_worker_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    int fd = vcs_begin_operation(g_arg.title_id);
    if (fd < 0 || (g_pending_action == ACT_UPLOAD && vcs_restore_pending(g_arg.title_id))) {
        g_worker_ok = 0;
        sceClibSnprintf(g_worker_title,sizeof(g_worker_title),"同步未开始");
        sceClibSnprintf(g_worker_msg,sizeof(g_worker_msg),"%s",fd<0 ?
            "本机存档正在使用，或存储卡不可写" : "恢复未完成或无法读取恢复标记，请核对备份");
    } else {
        run_sync();
    }
    if (fd >= 0) sceIoClose(fd);
    if (!g_worker_ok && (g_pending_action == ACT_RESTORE_LOCAL_BAK ||
        g_pending_action == ACT_DOWNLOAD_LATEST || g_pending_action == ACT_RESTORE_CLOUD_HIST))
        load_local_game_summary(g_arg.title_id);
    ui_log("[ui:worker] action=%d ok=%d msg='%s'", (int)g_pending_action, g_worker_ok, g_worker_msg);
    g_worker_thread_running = 0;
    __sync_synchronize();
    register_main_cb(on_main_worker_finished);
    return sceKernelExitDeleteThread(0);
}

/* ==================== Dialogs & Button Callbacks ==================== */

static void on_prog_dialog_cb(int32_t slot, sce::CommonGuiDialog::DIALOG_CB type, void *userdata) {
    (void)slot; (void)userdata;
    if (type == sce::CommonGuiDialog::DIALOG_CB_CANCEL || type == sce::CommonGuiDialog::DIALOG_CB_X) {
        ui_lock();
        if (g_committing || slot != g_dialog_slot || !g_busy) { ui_unlock(); return; }
        g_cancel_flag = 1;
        ui_unlock();
        vcs_dav_cancel(&g_cancel_flag);
        ui_lock();
        g_prog_gen = g_task_gen;
        sceClibSnprintf(g_prog_text, sizeof(g_prog_text), "正在取消操作...");
        ui_unlock();
        if (__sync_lock_test_and_set(&g_prog_cb_pending, 1) == 0) {
            register_main_cb(on_main_update_progress);
        }
    }
}

static void start_worker_with_progress(const char *title_utf8, const char *init_msg) {
    g_busy = 1;
    g_committing = 0;
    g_cancel_flag = 0;
    g_task_gen++;
    ui_lock();
    g_prog_val = 0.0f;
    g_prog_gen = g_task_gen;
    sceClibSnprintf(g_prog_text, sizeof(g_prog_text), "%s", init_msg);
    ui_unlock();

    paf::wstring title = utf8_to_wstr(title_utf8);
    paf::wstring msg   = utf8_to_wstr(init_msg);
    g_dialog_slot = sce::CommonGuiDialog::Dialog::Show(
        g_plugin, &title, &msg, &sce::CommonGuiDialog::Param::s_dialogCancelProgress,
        on_prog_dialog_cb, NULL);

    if (g_dialog_slot < 0) {
        g_busy=0;
        ui_log("[ui] progress dialog unavailable, aborting");
        return;
    }
    if (g_dialog_slot >= 0) {
        paf::ui::Widget *bar = sce::CommonGuiDialog::Dialog::GetWidget(g_dialog_slot, sce::CommonGuiDialog::REGISTER_ID_PROGRESSBAR);
        if (bar) {
            paf::ui::ProgressBar *pb = (paf::ui::ProgressBar *)bar;
            pb->paf::ui::ProgressBar::SetMinValue(0.0f);
            pb->paf::ui::ProgressBar::SetMaxValue(100.0f);
            pb->paf::ui::ProgressBar::SetValue(5.0f);
        }
    }

    SceUID th = sceKernelCreateThread("vcs_sync_worker", sync_worker_thread, 0x10000100, 0x18000, 0, 0, NULL);
    g_worker_thread_running = 1;
    if (th >= 0 && sceKernelStartThread(th, 0, NULL) >= 0) return;
    if (th >= 0) sceKernelDeleteThread(th);
    g_worker_thread_running = 0;
    sceClibSnprintf(g_worker_title, sizeof(g_worker_title), "操作失败");
    sceClibSnprintf(g_worker_msg, sizeof(g_worker_msg), "无法启动工作线程，请稍后重试");
    register_main_cb(on_main_worker_finished);
}

static void close_list_page_if_open() {
    if (g_plugin && g_page_list) {
        paf::Plugin::PageCloseParam pcp;
        pcp.fade            = true;
        pcp.fade_time_ms    = 220.0f;
        pcp.transition_type = paf::Plugin::TransitionType_SlideFromRight;
        g_plugin->PageClose(paf::IDParam(PAGE_LIST), pcp);
        g_page_list = NULL;
    }
}

static void on_confirm_dialog_cb(int32_t slot, sce::CommonGuiDialog::DIALOG_CB type, void *userdata) {
    (void)userdata;
    sce::CommonGuiDialog::Dialog::Close(slot);
    g_dialog_slot = -1;

    if (type != sce::CommonGuiDialog::DIALOG_CB_YES) {
        g_pending_action = ACT_NONE;
        return;
    }

    close_list_page_if_open();
    if (g_pending_action == ACT_UPLOAD) {
        start_worker_with_progress("上传保存数据（WebDAV）", "正在准备上传...");
    } else if (g_pending_action == ACT_DOWNLOAD_LATEST || g_pending_action == ACT_RESTORE_CLOUD_HIST) {
        start_worker_with_progress("下载保存数据（WebDAV）", "正在准备下载...");
    } else if (g_pending_action == ACT_RESTORE_LOCAL_BAK) {
        start_worker_with_progress("恢复本机回滚备份", "正在准备恢复...");
    }
}

static void show_ok_msg(const char *title_utf8, const char *msg_utf8) {
    if (!g_plugin || g_dialog_slot >= 0) return;
    paf::wstring title = utf8_to_wstr(title_utf8);
    paf::wstring msg   = utf8_to_wstr(msg_utf8);
    g_dialog_slot = sce::CommonGuiDialog::Dialog::Show(
        g_plugin, &title, &msg, &sce::CommonGuiDialog::Param::s_dialogOk, on_ok_dialog_cb, NULL);
}

static void prompt_action(WorkerAction act, int idx, const char *title_utf8, const char *msg_utf8) {
    if (!g_plugin || g_busy || g_closing || g_status_thread_running || g_dialog_slot >= 0) return;
    g_pending_action = act;
    g_pending_index  = idx;
    g_pending_close_game = vcs_is_game_running(g_arg.title_id);
    ui_log("[game] action=%d state=%d",(int)act,g_pending_close_game);
    if (g_pending_close_game < 0) {
        g_pending_action = ACT_NONE;
        show_ok_msg("无法确认游戏状态", "请关闭游戏后重试。若仍失败，请查看日志中的 [game]。");
        return;
    }

    char full_msg[320];
    if (g_pending_close_game) {
        sceClibSnprintf(full_msg, sizeof(full_msg),
                        "检测到该游戏正在后台运行，进行此操作将先结束应用程序。\n\n%s", msg_utf8);
    } else {
        sceClibSnprintf(full_msg, sizeof(full_msg), "%s", msg_utf8);
    }

    paf::wstring title = utf8_to_wstr(title_utf8);
    paf::wstring msg   = utf8_to_wstr(full_msg);
    g_dialog_slot = sce::CommonGuiDialog::Dialog::Show(
        g_plugin, &title, &msg, &sce::CommonGuiDialog::Param::s_dialogYesNo, on_confirm_dialog_cb, NULL);
    ui_log("[ui] prompt_action act=%d idx=%d close_game=%d -> dialog_slot=%d",
           (int)act, idx, g_pending_close_game, g_dialog_slot);
}

static void on_btn_upload(int32_t type, paf::ui::Handler *self, paf::ui::Event *e, void *ud) {
    (void)type; (void)self; (void)e; (void)ud;
    if (g_busy) return;
    if (g_status_thread_running) {
        show_ok_msg("请稍候", "正在查询 WebDAV存档状态，请稍等片刻再上传。");
        return;
    }
    if (!g_cfg_ready) {
        show_ok_msg("未配置WebDAV", "请先打开桌面上的 VitaCloudSave 配置WebDAV账号和应用密码。");
        return;
    }
    if (vcs_restore_pending(g_arg.title_id)) {
        show_ok_msg("上次恢复未完成", "请先从本机备份或云端恢复，暂不能上传。");
        return;
    }
    if (!g_cloud_fetched || g_cloud_err[0]) {
        show_ok_msg("无法核对云端版本","请检查网络或云端元数据，重新打开后再上传。");
        return;
    }
    if (g_local_files <= 0) {
        show_ok_msg("无法上传", "本机暂无该游戏的保存数据。");
        return;
    }
    prompt_action(ACT_UPLOAD, -1, "上传保存数据",
                  "要将本机保存数据解密并上传到WebDAV吗？\n上传成功后按设置保留历史快照。");
}

static void on_btn_download(int32_t type, paf::ui::Handler *self, paf::ui::Event *e, void *ud) {
    (void)type; (void)self; (void)e; (void)ud;
    if (g_busy) return;
    if (!g_cfg_ready) {
        show_ok_msg("未配置WebDAV", "请先打开桌面上的 VitaCloudSave 配置WebDAV账号和应用密码。");
        return;
    }
    if (!g_cloud_fetched || g_status_thread_running) {
        show_ok_msg("请稍候", "正在查询 WebDAV存档状态，请稍等片刻再试。");
        return;
    }
    if (g_cloud_err[0]) {
        show_ok_msg("无法核对云端版本","请重新打开并确认云端状态后再下载。");
        return;
    }
    if (!g_cloud_info.exists) {
        show_ok_msg("暂无云存档", "WebDAV上还没有该游戏的保存数据。");
        return;
    }
    prompt_action(ACT_DOWNLOAD_LATEST, -1, "下载保存数据",
                  vcs_history_warning(&g_cloud_info,g_cloud_hist,g_cloud_hist_count) ?
                  "历史中有其他快照，上次上传可能未提交。仍要用云端已发布的版本覆盖本机吗？建议先取消并核对历史。" :
                  "要从WebDAV下载最新存档并覆盖本机保存数据吗？\n覆盖前将自动在本机留存一份回滚备份。");
}

static void on_btn_list_back(int32_t type, paf::ui::Handler *self, paf::ui::Event *e, void *ud) {
    (void)type; (void)self; (void)e; (void)ud;
    close_list_page_if_open();
}

static int g_list_first;
static paf::ui::Widget *g_list_rows[5];

static void refresh_list_rows() {
    int count = g_list_is_cloud ? g_cloud_hist_count : g_local_bak_count;
    for (int row = 0; row < 5; ++row) {
        paf::ui::Widget *btn = g_list_rows[row];
        if (!btn) continue;
        int idx = g_list_first + row;
        char label[160] = {0}, snap[128];
        if (count > 5 && row == 4) {
            sceClibSnprintf(label, sizeof(label), "%s    %d / %d",
                            g_list_first + 4 < count ? "下一页" : "返回第一页",
                            1 + g_list_first / 4, (count + 3) / 4);
        } else if (idx < count) {
            if (g_list_is_cloud)
                fmt_cloud_snapshot(&g_cloud_hist[idx], snap, sizeof(snap));
            else
                fmt_snap_name(g_local_baks[idx].filename, g_local_baks[idx].size, snap, sizeof(snap));
            sceClibSnprintf(label, sizeof(label), "#%d   %s", idx + 1, snap);
        }
        paf::wstring ws = utf8_to_wstr(label);
        btn->SetString(ws);
        btn->SetShowAlpha(label[0] ? 1.0f : 0.0f);
    }
}

static void on_btn_snapshot_item(int32_t type, paf::ui::Handler *self, paf::ui::Event *e, void *ud) {
    (void)type; (void)self; (void)e;
    int idx = (int)(uintptr_t)ud;
    int count = g_list_is_cloud ? g_cloud_hist_count : g_local_bak_count;
    if (count > 5 && idx == 4) {
        g_list_first = g_list_first + 4 < count ? g_list_first + 4 : 0;
        refresh_list_rows();
        return;
    }
    idx += g_list_first;
    if (g_list_is_cloud) {
        if (idx < 0 || idx >= g_cloud_hist_count) return;
        char label[128], msg[256];
        fmt_cloud_snapshot(&g_cloud_hist[idx], label, sizeof(label));
        sceClibSnprintf(msg, sizeof(msg),
                        "要下载并恢复以下云端历史快照吗？\n%s\n\n覆盖前将自动留存一份本机回滚备份。", label);
        prompt_action(ACT_RESTORE_CLOUD_HIST, idx, "恢复云端历史快照", msg);
    } else {
        if (idx < 0 || idx >= g_local_bak_count) return;
        char label[128], msg[256];
        fmt_snap_name(g_local_baks[idx].filename, g_local_baks[idx].size, label, sizeof(label));
        sceClibSnprintf(msg, sizeof(msg),
                        "要从以下本机回滚备份恢复存档吗？\n%s", label);
        prompt_action(ACT_RESTORE_LOCAL_BAK, idx, "恢复本机回滚备份", msg);
    }
}

static void on_btn_info(int32_t type, paf::ui::Handler *self, paf::ui::Event *e, void *ud) {
    (void)type; (void)self; (void)e;
    if (g_busy || g_status_thread_running || !g_plugin || g_page_list) return;
    g_list_is_cloud = (int)(uintptr_t)ud;
    ui_log("[ui] on_btn_info is_cloud=%d cloud_hist=%d local_bak=%d",
           g_list_is_cloud, g_cloud_hist_count, g_local_bak_count);

    if (g_list_is_cloud && (!g_cfg_ready || g_cloud_hist_count < 0)) {
        show_ok_msg("历史查询失败", "请检查网络、WebDAV 账号及 PROPFIND 权限，再重新打开。");
        return;
    }
    if (g_list_is_cloud && g_cloud_hist_count == 0) {
        show_ok_msg("云端历史快照", "云端暂无该游戏的历史快照。\n上传存档后将按设置保留历史快照。");
        return;
    }
    if (!g_list_is_cloud && g_local_bak_count == 0) {
        show_ok_msg("本机回滚备份", "本机暂无回滚备份。\n每次从云端下载覆盖前，插件都会自动在本机留存一份备份。");
        return;
    }

    paf::Plugin::PageOpenParam pop;
    pop.option          = paf::Plugin::PageOption_None;
    pop.fade            = true;
    pop.fade_time_ms    = 220.0f;
    pop.transition_type = paf::Plugin::TransitionType_SlideFromRight;
    g_page_list = g_plugin->PageOpen(paf::IDParam(PAGE_LIST), pop);
    if (!g_page_list) return;

    tint_bg_plane(g_page_list, "list");

    /* Hide Page 3's empty RCO scroll_view container (child index 2) so we can lay out clean centered rows */
    if (g_page_list->GetChildrenNum() >= 3) {
        paf::ui::Widget *rco_body = g_page_list->GetChild(2);
        if (rco_body) {
            rco_body->Hide();
            rco_body->SetShowAlpha(0.0f);
        }
    }

    paf::ui::Widget *back = g_page_list->FindChild(paf::IDParam(W_LIST_BACK_BTN));
    if (back) back->SetEventCallback(paf::ui::ButtonBase::CB_BTN_DECIDE, on_btn_list_back);
    g_page_list->SetEventCallback(paf::ui::Scene::CB_SCENE_ONCANCEL, on_btn_list_back);

    /* Centered header title & game subtitle directly on Page 3 */
    paf::ui::Widget *hdr = g_plugin->CreateWidget(
        g_page_list, "text", paf::IDParam(0x5401U), paf::IDParam(STYLE_TITLE_TEXT));
    if (hdr) {
        hdr->SetSize(860.0f, 44.0f, 0.0f);
        hdr->SetPos(0.0f, 204.0f, 0.0f);
        paf::wstring ws = utf8_to_wstr(g_list_is_cloud ? "云端历史快照（点击恢复）" : "本机回滚备份（点击恢复）");
        hdr->SetString(ws);
    }

    paf::ui::Widget *sub = g_plugin->CreateWidget(
        g_page_list, "text", paf::IDParam(0x5402U), paf::IDParam(STYLE_SUB_TEXT));
    if (sub) {
        sub->SetSize(780.0f, 32.0f, 0.0f);
        sub->SetPos(0.0f, 158.0f, 0.0f);
        paf::wstring ws = utf8_to_wstr(g_game_title);
        sub->SetString(ws);
    }

    /* Up to 5 wide Sony native list-row image_buttons (style 0x06F0B1F3, built-in 28px bold text, no '?' icon) */
    int count = g_list_is_cloud ? g_cloud_hist_count : g_local_bak_count;
    g_list_first = 0;
    memset(g_list_rows, 0, sizeof(g_list_rows));
    if (count > 5) count = 5;
    int created = 0;
    for (int i = 0; i < count; i++) {
        paf::ui::Widget *btn = g_plugin->CreateWidget(
            g_page_list, "image_button", paf::IDParam(0x5500U + (uint32_t)i), paf::IDParam(STYLE_LIST_ROW_BTN));
        if (btn) {
            created++;
            g_list_rows[i] = btn;
            btn->SetSize(780.0f, 62.0f, 0.0f);
            btn->SetPos(0.0f, 90.0f - (float)i * 72.0f, 0.0f);
            btn->SetEventCallback(paf::ui::ButtonBase::CB_BTN_DECIDE, on_btn_snapshot_item, (void *)(uintptr_t)i);
        }
    }
    refresh_list_rows();
    ui_log("[ui] Page3 built hdr=%p sub=%p btns=%d/%d", (void *)hdr, (void *)sub, created, count);
}

static void begin_overlay(const VcsNativeLaunchArg &request);
static void finish_close_on_main(void *) {
    unregister_main_cb(finish_close_on_main);
    if (g_session.phase != VCS_CLOSING) return;
    g_plugin = NULL;
    g_page_bg = g_page_main = g_page_list = NULL;
    int reopen = vcs_on_unloaded(&g_session);
    ui_log("[ui 2.1.6] closed gen=%u reopen=%d", g_session.generation, reopen);
    vcs_sample_memory("closed");
    if (reopen) begin_overlay(g_next);
}

static void on_plugin_unloaded(const char *) {
    register_main_cb(finish_close_on_main);
}

static void on_btn_close(int32_t type, paf::ui::Handler *self, paf::ui::Event *e, void *ud) {
    (void)type; (void)self; (void)e; (void)ud;
    if (g_closing || !g_plugin || g_busy)
        return;
    if (!vcs_on_close(&g_session)) return;
    g_closing = 1;
    if (g_status_thread_running) {
        g_query.cancel = 1;
        vcs_dav_cancel(&g_query.cancel);
    }
    ui_log("[ui] Closing official overlay...");

    if (g_dialog_slot >= 0) {
        sce::CommonGuiDialog::Dialog::Close(g_dialog_slot);
        g_dialog_slot = -1;
    }

    if (g_page_list) {
        paf::Plugin::PageCloseParam pcp_list;
        pcp_list.fade            = true;
        pcp_list.fade_time_ms    = 200.0f;
        pcp_list.transition_type = paf::Plugin::TransitionType_SlideFromRight;
        g_plugin->PageClose(paf::IDParam(PAGE_LIST), pcp_list);
        g_page_list = NULL;
    }

    paf::Plugin::PageCloseParam pcp;
    pcp.fade            = true;
    pcp.fade_time_ms    = 240.0f;
    pcp.transition_type = paf::Plugin::TransitionType_SlideFromTop;
    if (g_page_main) {
        g_plugin->PageClose(paf::IDParam(PAGE_MAIN), pcp);
        g_page_main = NULL;
    }
    if (g_page_bg) {
        g_plugin->PageClose(paf::IDParam(PAGE_BG), pcp);
        g_page_bg = NULL;
    }

    paf::Plugin::UnloadAsync(g_plugin, on_plugin_unloaded);
}

static void on_plugin_start(paf::Plugin *plugin) {
    g_plugin = plugin;
    ui_log("[ui] on_plugin_start plugin=%p tid='%s' prio=%d",
           (void *)plugin, g_arg.title_id, (int)plugin->GetDrawPriority());

    /* Open Page 1 (960x544 background) + Page 2 with Sony native slide-from-top & fade animation */
    paf::Plugin::PageOpenParam pop_bg;
    pop_bg.option          = paf::Plugin::PageOption_None;
    pop_bg.fade            = true;
    pop_bg.fade_time_ms    = 240.0f;
    pop_bg.transition_type = paf::Plugin::TransitionType_SlideFromTop;
    g_page_bg = plugin->PageOpen(paf::IDParam(PAGE_BG), pop_bg);
    tint_bg_plane(g_page_bg, "bg");

    /* Open Page 2 (Official Online Storage main overlay) with matching slide-from-top + fade */
    paf::Plugin::PageOpenParam pop;
    pop.option          = paf::Plugin::PageOption_None;
    pop.fade            = true;
    pop.fade_time_ms    = 240.0f;
    pop.transition_type = paf::Plugin::TransitionType_SlideFromTop;
    g_page_main = plugin->PageOpen(paf::IDParam(PAGE_MAIN), pop);
    if (!g_page_main) {
        ui_log("[ui] ERROR: PageOpen(0x%08X) returned NULL!", PAGE_MAIN);
        return;
    }

    /* Hide Auto-Upload controls per user requirement */
    hide_widget(g_page_main, W_AUTO_UPLOAD_TEXT);
    hide_widget(g_page_main, W_AUTO_UPLOAD_HELP);
    hide_widget(g_page_main, W_AUTO_UPLOAD_CHECK);

    paf::ui::Widget *w_dn = g_page_main->FindChild(paf::IDParam(W_BTN_DOWNLOAD));

    char provider[112];
    const char *host = strstr(g_cfg.webdav_url,"://");
    host = host ? host+3 : "";
    int host_len=0;
    while (host[host_len] && host[host_len]!='/' && host_len<40) ++host_len;
    sceClibSnprintf(provider,sizeof(provider),"在线存储（%.*s）",host_len ? host_len : 6,host_len ? host : "WebDAV");
    set_widget_text(g_page_main, W_HEADER_TITLE, provider);
    refresh_local_row_ui();
    refresh_cloud_row_ui();

    /* Bind official RCO buttons + hardware cancel */
    paf::ui::Widget *w_close = g_page_main->FindChild(paf::IDParam(W_BTN_CLOSE));
    paf::ui::Widget *w_up    = g_page_main->FindChild(paf::IDParam(W_BTN_UPLOAD));
    paf::ui::Widget *w_ci    = g_page_main->FindChild(paf::IDParam(W_CLOUD_INFO_BTN));
    paf::ui::Widget *w_li    = g_page_main->FindChild(paf::IDParam(W_LOCAL_INFO_BTN));

    if (w_close) w_close->SetEventCallback(paf::ui::ButtonBase::CB_BTN_DECIDE, on_btn_close);
    if (w_up)    w_up->SetEventCallback(paf::ui::ButtonBase::CB_BTN_DECIDE, on_btn_upload);
    if (w_dn)    w_dn->SetEventCallback(paf::ui::ButtonBase::CB_BTN_DECIDE, on_btn_download);
    if (w_ci)    w_ci->SetEventCallback(paf::ui::ButtonBase::CB_BTN_DECIDE, on_btn_info, (void *)1);
    if (w_li)    w_li->SetEventCallback(paf::ui::ButtonBase::CB_BTN_DECIDE, on_btn_info, (void *)0);
    g_page_main->SetEventCallback(paf::ui::Scene::CB_SCENE_ONCANCEL, on_btn_close);

    start_query();
}

static int32_t choose_overlay_draw_priority() {
    paf::Plugin *p_live = paf::Plugin::Find("livearea_plugin");
    if (!p_live) p_live = paf::Plugin::Find("topmenu_plugin");
    int32_t prio_live = p_live ? p_live->GetDrawPriority() : 50;

    static const char *probe[] = {
        "common_gui_dialog", "SceCommonGuiDialog", "dialog_plugin",
        "system_dialog_plugin", "notification_util_plugin", "impose_plugin"
    };
    for (size_t i = 0; i < sizeof(probe) / sizeof(probe[0]); i++) {
        paf::Plugin *p = paf::Plugin::Find(probe[i]);
        if (p) ui_log("[ui] probe plugin '%s' prio=%d", probe[i], (int)p->GetDrawPriority());
    }

    /* Place strictly 1 above livearea_plugin (50 -> 49) so SceCommonGuiDialog stays in front! */
    int32_t chosen = prio_live - 1;
    ui_log("[ui] chosen draw_priority=%d (livearea=%d)", (int)chosen, (int)prio_live);
    return chosen;
}

static void release_entry_input(bool pad, bool touch) {
    // Only match one lock observed on entry. Never drain other dialogs' locks.
    if (touch && paf::inputdevice::touchscreen::IsLocked(0))
        paf::inputdevice::touchscreen::Unlock(0);
    if (pad && paf::inputdevice::pad::IsLocked())
        paf::inputdevice::pad::Unlock();
    ui_log("[ui:input] gen=%u after entry pad=%d touch=%d", g_session.generation,
           (int)paf::inputdevice::pad::IsLocked(), (int)paf::inputdevice::touchscreen::IsLocked(0));
}

static void close_after_load(void *) {
    unregister_main_cb(close_after_load);
    on_btn_close(0, NULL, NULL, NULL);
}

static void on_plugin_loaded(paf::Plugin *plugin) {
    if (g_session.phase != VCS_LOADING) return;
    release_entry_input(g_pad_locked, g_touch_locked);
    if (!plugin || !g_plugin) {
        ui_log("[ui 2.1.6] PAF load failed");
        g_session.phase = VCS_CLOSING;
        g_closing = 1;
        register_main_cb(finish_close_on_main);
        return;
    }
    if (vcs_on_loaded(&g_session) || !g_page_main) register_main_cb(close_after_load);
}

static void begin_overlay(const VcsNativeLaunchArg &request) {
    VcsTap action = vcs_on_tap(&g_session);
    bool pad = paf::inputdevice::pad::IsLocked();
    bool touch = paf::inputdevice::touchscreen::IsLocked(0);
    ui_log("[ui 2.1.6] gen=%u tid=%s tap=%d pad=%d touch=%d",
           g_session.generation, request.title_id, (int)action, (int)pad, (int)touch);
    if (action == VCS_DEFER) {
        g_next = request;
        return;
    }
    if (action == VCS_FOCUS) {
        if (g_session.phase == VCS_LOADING) {
            g_pad_locked |= pad;
            g_touch_locked |= touch;
        }
        if (g_session.phase == VCS_VISIBLE && g_dialog_slot < 0 && !g_busy)
            release_entry_input(pad, touch);
        return;
    }
    g_pad_locked = pad;
    g_touch_locked = touch;
    g_arg = request;
    g_dialog_slot = -1;
    g_closing = g_busy = g_cancel_flag = 0;
    g_pending_action = ACT_NONE;
    g_pending_index = -1;
    g_cloud_fetched = 0;
    g_cloud_hist_count = -1;
    g_cloud_err[0] = 0;
    memset(&g_cloud_info, 0, sizeof(g_cloud_info));
    g_cfg_ready = vcs_dav_load_config(&g_cfg);
    load_local_game_summary(g_arg.title_id);
    char rco_path[128];
    vcs_sample_memory("open");
    vcs_ensure_patched_rco(rco_path, sizeof(rco_path));
    paf::Plugin::InitParam ip;
    ip.name = "vitacloud_online_storage";
    ip.caller_name = "__main__";
    ip.resource_file = rco_path;
    ip.start_func = on_plugin_start;
    ip.draw_priority = choose_overlay_draw_priority();
    ip.unload_callback = (paf::Plugin::UnloadCallback *)g_arg.shell_unload_cb;
    ip.param = g_arg.shell_param;
    // The custom plugin does not implement Sony's online_storage interface.
    paf::Plugin::LoadAsync(ip, on_plugin_loaded, paf::Plugin::LoadUnloadOption_DontLockInputDevice);
}

static void deliver_request(void *ud) {
    paf::common::MainThreadCallList::Unregister(deliver_request, ud);
    VcsNativeLaunchArg request = *(VcsNativeLaunchArg *)ud;
    free(ud);
    begin_overlay(request);
}

static int submit_request(const VcsNativeLaunchArg *arg) {
    VcsNativeLaunchArg *copy = (VcsNativeLaunchArg *)malloc(sizeof(*arg));
    if (!copy) return 0;
    *copy = *arg;
    paf::common::MainThreadCallList::Register(deliver_request, copy);
    return 1;
}

extern "C" {
int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));
int module_start(SceSize args, void *argp) {
    if (!argp || args != sizeof(VcsUiBootstrap)) return SCE_KERNEL_START_NO_RESIDENT;
    VcsUiBootstrap *boot = (VcsUiBootstrap *)argp;
    if (boot->abi != VCS_UI_ABI || !boot->submit ||
        sceKernelCreateLwMutex(&g_ui_mtx, "vcs_ui_mtx", 0, 0, NULL) < 0)
        return SCE_KERNEL_START_NO_RESIDENT;
    g_ui_mtx_inited = 1;
    *boot->submit = submit_request;
    return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp) {
    (void)args; (void)argp;
    // Loaded once per SceShell process. Never evict executable code under PAF.
    return SCE_KERNEL_STOP_CANCEL;
}
}
