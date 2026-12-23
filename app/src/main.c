#include "../../modules/server.h"
#include "config.h"
#include "game_info.h"
#include "ime.h"
#include "pfs_save.h"
#include "ui.h"
#include "../../modules/history_time.h"
#include "webdav.h"
#include "../../modules/operation.h"

#include <psp2/apputil.h>
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include <psp2/touch.h>

#include <stdio.h>
#include <string.h>

static void flush_input_state(SceCtrlData *old_pad, int *prev_touching) {
    /* Wait for spammed buttons to be released (up to 400ms) and sync pad/touch state */
    SceCtrlData p;
    memset(&p, 0, sizeof(p));
    for (int i = 0; i < 20; i++) {
        sceKernelDelayThread(20 * 1000);
        sceCtrlPeekBufferPositive(0, &p, 1);
        if ((p.buttons & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_TRIANGLE | SCE_CTRL_SQUARE)) == 0 && i >= 4)
            break;
    }
    if (old_pad)
        *old_pad = p;

    SceTouchData t;
    memset(&t, 0, sizeof(t));
    sceTouchPeek(SCE_TOUCH_PORT_FRONT, &t, 1);
    if (prev_touching)
        *prev_touching = (t.reportNum > 0);
}

/* Jobs use an isolated state snapshot. Only the main thread renders or
 * touches textures. Progress can be dropped when the mailbox is busy. */
enum { JOB_QUERY=100, JOB_TEST };
static VcsAppState job;
static int job_type, done, mailbox;
static struct { char title[128], stage[160]; float value; double speed; } report;
static void start_job(VcsAppState *st,int type);
static void job_progress(VcsAppState *st,float pct,double speed,const char *stage) {
    if (__sync_lock_test_and_set(&mailbox,1)) return;
    snprintf(report.title,sizeof(report.title),"%s",st->progress_title);
    snprintf(report.stage,sizeof(report.stage),"%s",stage ? stage : "");
    report.value=pct;
    report.speed=speed;
    __sync_lock_release(&mailbox);
}

static void progress_trampoline(float pct, double speed_kbs, const char *stage, void *ud) {
    VcsAppState *st = (VcsAppState *)ud;
    job_progress(st, pct, speed_kbs, stage);
}

static void show_message(VcsAppState *st, int is_error, const char *title, const char *body) {
    st->modal = VCS_MODAL_MESSAGE;
    st->modal_is_error = is_error;
    snprintf(st->modal_title, sizeof(st->modal_title), "%s", title ? title : "");
    snprintf(st->modal_body, sizeof(st->modal_body), "%s", body ? body : "");
}

static void refresh_current_game_cloud(VcsAppState *st) {
    st->is_loading = 1;
    vcs_refresh_game_local_stats(&st->cur_game);
    st->local_backup_count = vcs_list_local_backups(st->cur_game.title_id, st->local_backups, VCS_MAX_LOCAL_BACKUPS);

    st->restore_status=vcs_restore_pending(st->cur_game.title_id);
    st->remote_checked = 0;
    st->remote_ok = 0;
    st->remote_err[0] = '\0';
    snprintf(st->progress_title,sizeof(st->progress_title),"正在刷新");
    job_progress(st,0.1f,0,"正在查询云端存档和历史快照...");

    char err[256] = {0};
    int ok = vcs_webdav_fetch_status(&st->cfg,
                                     st->cur_game.title_id,
                                     &st->remote_info,
                                     st->cloud_history,
                                     VCS_MAX_HISTORY_ITEMS,
                                     &st->cloud_history_count,
                                     err,
                                     sizeof(err));
    st->remote_checked = 1;
    st->remote_ok = ok;
    st->verified=0;
    if (!ok) {
        snprintf(st->remote_err, sizeof(st->remote_err), "%s", err);
    }
    st->is_loading = 0;
}

static void enter_game_sync(VcsAppState *st, const char *title_id) {
    if (st->is_loading)
        return;
    vcs_load_game_info(title_id, &st->cur_game);
    vcs_ui_load_cur_icon(st);
    st->screen = VCS_SCREEN_GAME_SYNC;
    st->action_sel = 0;
    st->modal = VCS_MODAL_NONE;
    st->remote_checked=st->remote_ok=st->verified=0;
    st->cloud_history_count=-1;
    st->local_backup_count=0;
    memset(&st->remote_info,0,sizeof(st->remote_info));
    start_job(st,JOB_QUERY);
}

static void do_upload(VcsAppState *st) {
    if (st->is_loading)
        return;
    st->is_loading = 1;
    snprintf(st->progress_title, sizeof(st->progress_title), "正在上传保存数据");
    job_progress(st, 0.02f, 0.0, "正在通过 PFS 解密并打包本机存档...");

    char tmp_zip[256];
    snprintf(tmp_zip, sizeof(tmp_zip), "%s/upload_%s.zip", VCS_TMP_DIR, st->cur_game.title_id);

    uint64_t zip_size = 0;
    int file_count = 0;
    char sha256[65] = {0};
    char err[256] = {0};

    if (!vcs_pack_save_to_zip(st->cur_game.title_id, tmp_zip, &zip_size, sha256, &file_count, err, sizeof(err))) {
        st->show_progress = 0;
        st->is_loading = 0;
        show_message(st, 1, "上传失败", err);
        return;
    }

    int ok = vcs_webdav_upload_save(&st->cfg,
                                    st->cur_game.title_id,
                                    st->cur_game.title,
                                    tmp_zip, &st->remote_info,
                                    zip_size,
                                    sha256,
                                    file_count,
                                    progress_trampoline,
                                    st,
                                    err,
                                    sizeof(err));
    sceIoRemove(tmp_zip);
    st->show_progress = 0;

    if (!ok) {
        st->is_loading = 0;
        st->remote_ok=st->verified=0;
        st->cloud_history_count=-1;
        memset(&st->remote_info,0,sizeof(st->remote_info));
        snprintf(st->remote_err,sizeof(st->remote_err),"上传未确认，请按 □ 刷新核对");
        show_message(st, 1, "上传失败", err);
        return;
    }

    refresh_current_game_cloud(st);
    st->verified=st->remote_ok && st->remote_info.exists && !strcmp(st->remote_info.sha256,sha256);
    char sz[32], msg[256];
    vcs_fmt_size(zip_size, sz, sizeof(sz));
    snprintf(msg, sizeof(msg), "已安全上传 %s（%d 个文件），并归档历史快照。", sz, file_count);
    show_message(st, ok == 2, ok == 2 ? "上传需核对" : "上传完成", ok == 2 ? err : msg);
}

static void do_download_rel(VcsAppState *st, const char *rel_path, const char *expected_sha256) {
    if (st->is_loading)
        return;
    st->is_loading = 1;
    snprintf(st->progress_title, sizeof(st->progress_title), "正在下载保存数据");
    job_progress(st, 0.02f, 0.0, "正在连接云端...");

    char tmp_zip[256];
    snprintf(tmp_zip, sizeof(tmp_zip), "%s/download_%s.zip", VCS_TMP_DIR, st->cur_game.title_id);

    char err[256] = {0};
    if (!vcs_webdav_download_file(&st->cfg, rel_path, tmp_zip, expected_sha256,
                                  progress_trampoline, st, err, sizeof(err))) {
        sceIoRemove(tmp_zip);
        st->show_progress = 0;
        st->is_loading = 0;
        show_message(st, 1, "下载失败", err);
        return;
    }

    job_progress(st, 0.96f, 0.0, "正在恢复存档，请勿关机");
    int latest=expected_sha256 && *expected_sha256;
    char digest[65]={0};
    if (latest) snprintf(digest,sizeof(digest),"%s",expected_sha256);
    int ok = vcs_restore_save_from_zip(st->cur_game.title_id, tmp_zip, 1, err, sizeof(err));
    sceIoRemove(tmp_zip);
    st->show_progress = 0;

    if (!ok) {
        st->is_loading = 0;
        show_message(st, 1, "写入存档失败", err);
        return;
    }

    refresh_current_game_cloud(st);
    st->verified=latest && st->remote_ok && st->remote_info.exists && !strcmp(st->remote_info.sha256,digest);
    show_message(st, 0, "下载并还原成功", "存档已写入本机，可直接进入游戏续玩！");
}

static void do_restore_local_backup(VcsAppState *st, int idx) {
    if (st->is_loading || idx < 0 || idx >= st->local_backup_count)
        return;
    st->is_loading = 1;

    snprintf(st->progress_title, sizeof(st->progress_title), "正在恢复本机回滚备份");
    job_progress(st, 0.40f, 0.0, "正在恢复存档，请勿关机");

    char err[256] = {0};
    int ok = vcs_restore_save_from_zip(st->cur_game.title_id, st->local_backups[idx].full_path, 1, err, sizeof(err));
    st->show_progress = 0;

    if (!ok) {
        st->is_loading = 0;
        show_message(st, 1, "恢复失败", err);
        return;
    }

    refresh_current_game_cloud(st);
    show_message(st, 0, "回滚成功", "已恢复所选的本机备份存档。");
}

static int require_closed_game(VcsAppState *st) {
    st->cur_game.is_running = vcs_is_title_running(st->cur_game.title_id);
    if (st->cur_game.is_running<0) {
        show_message(st,1,"无法读取游戏状态","请关闭游戏后重试。");
        return 0;
    }
    if (st->cur_game.is_running) {
        show_message(st, 1, "请先关闭游戏", "检测到该游戏正在后台挂起，请先关闭游戏后再操作存档。");
        return 0;
    }
    return 1;
}

static int sync_thread(SceSize args,void *data) {
    (void)args; (void)data;
    VcsAppState *st=&job;
    int idx=st->confirm_target_idx;
    const char *tid=st->cur_game.title_id;
    if (job_type==JOB_QUERY) {
        refresh_current_game_cloud(st);
        int pending=vcs_restore_pending(tid);
        if (pending) show_message(st,1,"暂不能上传",pending<0 ?
            "无法读取恢复标记，请检查存储卡。" : "上次恢复未完成，请先从本机备份或云端恢复。");
    } else if (job_type==JOB_TEST) {
        char err[256]={0};
        if (vcs_webdav_test(&st->cfg,err,sizeof(err))) {
            if (st->screen==VCS_SCREEN_GAME_SYNC) refresh_current_game_cloud(st);
            show_message(st,0,"连接成功","读写、移动、历史查询及清理测试通过。");
        } else show_message(st,1,"连接失败",err);
    } else {
        st->verified=0;
        int fd=vcs_begin_operation(tid);
        if (fd<0) show_message(st,1,"同步未开始","存档正在使用，或本机存储卡不可写。");
        else {
            if (job_type==VCS_CONFIRM_UPLOAD) {
                if (vcs_restore_pending(tid) || !st->remote_ok)
                    show_message(st,1,"上传已中止","请检查本机恢复状态并重新查询云端。");
                else do_upload(st);
            } else if (job_type==VCS_CONFIRM_DOWNLOAD_LATEST) {
                do_download_rel(st,st->remote_info.latest_path,st->remote_info.sha256);
            } else if (job_type==VCS_CONFIRM_DOWNLOAD_HISTORY && idx>=0 && idx<st->cloud_history_count) {
                /* The game may have resumed while the confirmation was open. */
                if (require_closed_game(st)) do_download_rel(st,st->cloud_history[idx].rel_path,NULL);
            } else if (job_type==VCS_CONFIRM_RESTORE_LOCAL_BACKUP) {
                if (require_closed_game(st)) do_restore_local_backup(st,idx);
            }
            st->restore_status=vcs_restore_pending(tid);
            sceIoClose(fd);
        }
    }
    st->is_loading=st->show_progress=0;
    __atomic_store_n(&done,1,__ATOMIC_RELEASE);
    return sceKernelExitDeleteThread(0);
}

static void start_job(VcsAppState *st,int type) {
    if (st->is_loading) return;
    job_type=type;
    job=*st;
    done=mailbox=0;
    snprintf(job.progress_title,sizeof(job.progress_title),"%s",type==JOB_TEST ? "测试 WebDAV" : "存档同步");
    job_progress(&job,0.01f,0,"正在准备...");
    st->is_loading=1;
    SceUID th=sceKernelCreateThread("vcs_app_sync",sync_thread,0x10000100,256*1024,0,0,NULL);
    if (th>=0 && sceKernelStartThread(th,0,NULL)>=0) return;
    if (th>=0) sceKernelDeleteThread(th);
    st->is_loading=0;
    show_message(st,1,"同步未开始","无法启动工作线程，请关闭其他应用后重试。");
}

static void poll_job(VcsAppState *st) {
    if (__atomic_load_n(&done,__ATOMIC_ACQUIRE)) {
        *st=job;
    } else if (!__sync_lock_test_and_set(&mailbox,1)) {
        st->show_progress=1;
        st->progress_val=report.value;
        st->progress_speed_kbs=report.speed;
        memcpy(st->progress_title,report.title,sizeof(report.title));
        memcpy(st->progress_stage,report.stage,sizeof(report.stage));
        __sync_lock_release(&mailbox);
    }
}

static void scan_games(VcsAppState *st) {
    int n=vcs_scan_savedata_games(st->games,VCS_MAX_GAMES);
    st->game_overflow=n>VCS_MAX_GAMES;
    st->game_count=st->game_overflow ? VCS_MAX_GAMES : n;
}

static int persist_settings(VcsAppState *st, const VcsConfig *previous) {
    if (!vcs_config_save(&st->cfg)) {
        st->cfg = *previous;
        st->is_loading = 0;
        show_message(st, 1, "保存失败", "无法写入配置，请检查剩余空间。已保留原设置。");
        return 0;
    }
    if (st->modal_sel <= 2) {
        st->verified = st->remote_checked = st->remote_ok = st->cloud_history_count = 0;
        memset(&st->remote_info, 0, sizeof(st->remote_info));
    }
    return 1;
}

static int edit_field(VcsAppState *st,const char *title,const char *initial,char *out,size_t cap,int password) {
    int result=vcs_ime_edit_text(title,initial,out,cap,password);
    if (result<0) show_message(st,1,"内容过长","无法完整保存该输入，已保留原设置。");
    return result==1;
}

static void handle_settings_enter(VcsAppState *st) {
    VcsConfig previous = st->cfg;
    char tmp[256];
    switch (st->modal_sel) {
        case 0:
            if (edit_field(st,"WebDAV 服务器地址", st->cfg.webdav_url, tmp, sizeof(tmp), 0)) {
                if (!vcs_server_url(tmp)) {
                    show_message(st,1,"地址无效","请填写完整的 HTTPS WebDAV 地址，不要包含账号、空格或查询参数。");
                    break;
                }
                snprintf(st->cfg.webdav_url, sizeof(st->cfg.webdav_url), "%s", tmp);
                if (!persist_settings(st, &previous)) return;
            }
            break;
        case 1:
            if (edit_field(st,"WebDAV 账号", st->cfg.username, tmp, sizeof(tmp), 0)) {
                if (strlen(tmp) >= sizeof(st->cfg.username)) {
                    show_message(st, 1, "内容过长", "请缩短输入内容，原设置已保留。");
                    break;
                }
                memcpy(st->cfg.username, tmp, strlen(tmp) + 1);
                if (!persist_settings(st, &previous)) return;
            }
            break;
        case 2:
            if (edit_field(st,"WebDAV 应用密码", st->cfg.password, tmp, sizeof(tmp), 1)) {
                if (strlen(tmp) >= sizeof(st->cfg.password)) {
                    show_message(st, 1, "内容过长", "请缩短输入内容，原设置已保留。");
                    break;
                }
                memcpy(st->cfg.password, tmp, strlen(tmp) + 1);
                if (!persist_settings(st, &previous)) return;
            }
            break;
        case 3:
            if (edit_field(st,"本机设备名称", st->cfg.device_name, tmp, sizeof(tmp), 0)) {
                if (strlen(tmp) >= sizeof(st->cfg.device_name)) {
                    show_message(st, 1, "内容过长", "请缩短输入内容，原设置已保留。");
                    break;
                }
                memcpy(st->cfg.device_name, tmp, strlen(tmp) + 1);
                if (!persist_settings(st, &previous)) return;
            }
            break;
        case 4: {
            if (st->is_loading)
                break;
            if (!persist_settings(st, &previous)) return;
            start_job(st,JOB_TEST);
            break;
        }
    }
}

static void trigger_action(VcsAppState *st, int action_idx) {
    if (!require_closed_game(st)) return;
    if (!vcs_config_is_ready(&st->cfg)) {
        st->modal = VCS_MODAL_SETTINGS;
        st->modal_sel = 0;
        return;
    }

    if (action_idx == 0) {
        if (vcs_restore_pending(st->cur_game.title_id)) {
            show_message(st, 1, "上次恢复未完成", "请先从本机备份或云端恢复。");
            return;
        }
        if (!st->remote_ok) {
            show_message(st,1,"暂不能上传","请先按 □ 刷新并核对云端版本。");
            return;
        }
        if (!st->cur_game.has_local_save || !st->cur_game.local_file_count) {
            show_message(st, 1, "无法上传", "本机未找到该游戏的存档。");
            return;
        }
        st->modal = VCS_MODAL_CONFIRM;
        st->modal_sel = 0;
        st->confirm_action = VCS_CONFIRM_UPLOAD;
        snprintf(st->modal_title, sizeof(st->modal_title), "确认上传保存数据");
        if (st->remote_ok && st->remote_info.exists && (!st->remote_info.utc || st->remote_info.updated_at > st->cur_game.local_mtime + 10)) {
            snprintf(st->modal_body, sizeof(st->modal_body), "提示：云端较新或旧版时间无法比较。仍要用本机覆盖云端吗？（旧版会自动留存快照）");
        } else {
            snprintf(st->modal_body, sizeof(st->modal_body), "将把《%s》的本机存档上传至云端，确定继续？", st->cur_game.title);
        }
    } else {
        if (!st->remote_ok || !st->remote_info.exists) {
            show_message(st, 1, "无法下载", "云端暂无该游戏的存档。");
            return;
        }
        st->modal = VCS_MODAL_CONFIRM;
        st->modal_sel = 0;
        st->confirm_action = VCS_CONFIRM_DOWNLOAD_LATEST;
        snprintf(st->modal_title, sizeof(st->modal_title), "确认下载保存数据");
        snprintf(st->modal_body, sizeof(st->modal_body), "%s",
                 vcs_history_warning(&st->remote_info,st->cloud_history,st->cloud_history_count) ?
                 "历史中有其他快照，上次上传可能未提交。仍要用已发布的版本覆盖本机吗？建议先取消并核对历史。" :
                 "将用云端存档覆盖本机存档（覆盖前会自动留存本机回滚备份），确定继续？");
    }
}

static void handle_touch_on_sync(VcsAppState *st, int tx, int ty) {
    /* Map Vita front touch (1920x1088) to 960x544 */
    int x = tx / 2;
    int y = ty / 2;
    if (st->modal == VCS_MODAL_NONE && st->screen == VCS_SCREEN_GAME_SYNC) {
        if (x >= 130 && x <= 830) {
            if (y >= 362 && y <= 418) {
                st->action_sel = 0;
                trigger_action(st, 0);
            } else if (y >= 428 && y <= 484) {
                st->action_sel = 1;
                trigger_action(st, 1);
            }
        }
    }
}

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    SceAppUtilInitParam app_init;
    SceAppUtilBootParam app_boot;
    memset(&app_init, 0, sizeof(app_init));
    memset(&app_boot, 0, sizeof(app_boot));
    sceAppUtilInit(&app_init, &app_boot);

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);

    vcs_ensure_dirs();
    int net_rc = vcs_net_init();

    static VcsAppState st;
    memset(&st, 0, sizeof(st));
    int config_rc=vcs_config_load(&st.cfg);
    if (!vcs_ui_init(&st)) {
        vcs_log("UI initialization failed");
        vcs_ui_term(&st);
        vcs_net_term();
        sceAppUtilShutdown();
        return 1;
    }

    char pfs_err[256] = {0};
    int pfs_rc = vcs_pfs_init(pfs_err, sizeof(pfs_err));

    /* Compatibility with the archived launch.txt plugin. */
    char launch_tid[16] = {0};
    if (vcs_consume_launch_title_id(launch_tid, sizeof(launch_tid))) {
        st.direct_launch_mode = 1;
        if (pfs_rc>=0 && net_rc>=0 && config_rc>=0 && vcs_server_url(st.cfg.webdav_url)) {
            enter_game_sync(&st, launch_tid);
        } else {
            st.direct_launch_mode=0;
            st.screen=VCS_SCREEN_GAME_LIST;
            scan_games(&st);
        }
    } else {
        st.direct_launch_mode = 0;
        st.screen = VCS_SCREEN_GAME_LIST;
        scan_games(&st);
    }

    if (pfs_rc < 0) {
        show_message(&st, 1, "PFS 解密模块初始化失败", pfs_err);
    } else if (config_rc<0 || !vcs_server_url(st.cfg.webdav_url)) {
        show_message(&st,1,"配置无效","请检查 config.ini 的字段长度和 HTTPS 地址。");
    } else if (net_rc < 0) {
        show_message(&st, 1, "网络初始化失败", "请重启应用后重试。本机备份仍可用。");
    }

    SceCtrlData pad={0}, old_pad;
    memset(&old_pad, 0, sizeof(old_pad));
    int prev_touching = 0;

    const unsigned int BTN_OK     = st.enter_is_circle ? SCE_CTRL_CIRCLE : SCE_CTRL_CROSS;
    const unsigned int BTN_CANCEL = st.enter_is_circle ? SCE_CTRL_CROSS  : SCE_CTRL_CIRCLE;

    while (!st.should_exit) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned int pressed = st.is_loading ? 0 : (pad.buttons & ~old_pad.buttons);
        old_pad = pad;

        /* Basic touchscreen tap detection (suppressed while loading) */
        SceTouchData touch;
        memset(&touch, 0, sizeof(touch));
        sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1);
        if (!st.is_loading && touch.reportNum > 0 && !prev_touching) {
            VcsModalType before = st.modal;
            handle_touch_on_sync(&st, touch.report[0].x, touch.report[0].y);
            if (st.modal != before) pressed = 0;
        }
        prev_touching = (touch.reportNum > 0);

        if (st.is_loading) {
            poll_job(&st);
            vcs_ui_render(&st);
            continue;
        }

        if (st.modal != VCS_MODAL_NONE) {
            if (st.modal == VCS_MODAL_MESSAGE) {
                if (pressed & (BTN_OK | BTN_CANCEL)) {
                    st.modal = VCS_MODAL_NONE;
                }
            } else if (st.modal == VCS_MODAL_CONFIRM) {
                if (pressed & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) {
                    st.modal_sel = 1 - st.modal_sel;
                } else if (pressed & BTN_CANCEL) {
                    st.modal = VCS_MODAL_NONE;
                } else if (pressed & BTN_OK) {
                    int do_it = (st.modal_sel == 1);
                    VcsConfirmAction act = st.confirm_action;
                    st.modal = VCS_MODAL_NONE;
                    if (do_it) {
                        if (act==VCS_CONFIRM_EXIT) st.should_exit=1;
                        else start_job(&st,act);
                        flush_input_state(&old_pad, &prev_touching);
                    }
                }
            } else if (st.modal == VCS_MODAL_MENU) {
                if (pressed & SCE_CTRL_UP)   st.modal_sel = (st.modal_sel + 2) % 3;
                if (pressed & SCE_CTRL_DOWN) st.modal_sel = (st.modal_sel + 1) % 3;
                if (pressed & (BTN_CANCEL | SCE_CTRL_TRIANGLE)) st.modal = VCS_MODAL_NONE;
                if (pressed & BTN_OK) {
                    if (st.modal_sel == 0) {
                        st.modal = VCS_MODAL_CLOUD_HISTORY;
                        st.modal_sel = 0;
                    } else if (st.modal_sel == 1) {
                        st.local_backup_count = vcs_list_local_backups(st.cur_game.title_id, st.local_backups, VCS_MAX_LOCAL_BACKUPS);
                        st.modal = VCS_MODAL_LOCAL_BACKUPS;
                        st.modal_sel = 0;
                    } else {
                        st.modal = VCS_MODAL_SETTINGS;
                        st.modal_sel = 0;
                    }
                }
            } else if (st.modal == VCS_MODAL_CLOUD_HISTORY) {
                int max_show = st.cloud_history_count;
                if (max_show > 0) {
                    if (pressed & SCE_CTRL_UP)   st.modal_sel = (st.modal_sel + max_show - 1) % max_show;
                    if (pressed & SCE_CTRL_DOWN) st.modal_sel = (st.modal_sel + 1) % max_show;
                    if ((pressed & BTN_OK) && require_closed_game(&st)) {
                        st.confirm_action = VCS_CONFIRM_DOWNLOAD_HISTORY;
                        st.confirm_target_idx = st.modal_sel;
                        st.modal = VCS_MODAL_CONFIRM;
                        st.modal_sel = 0;
                        snprintf(st.modal_title, sizeof(st.modal_title), "确认恢复历史快照");
                        char when[64];
                        vcs_history_time(&st.cloud_history[st.confirm_target_idx],when,sizeof(when));
                        snprintf(st.modal_body,sizeof(st.modal_body),"确定下载并恢复快照 %s ？（覆盖前会自动备份本机旧档）",when);
                    }
                }
                if (pressed & BTN_CANCEL) { st.modal = VCS_MODAL_MENU; st.modal_sel = 0; }
            } else if (st.modal == VCS_MODAL_LOCAL_BACKUPS) {
                int max_show = st.local_backup_count;
                if (max_show > 0) {
                    if (pressed & SCE_CTRL_UP)   st.modal_sel = (st.modal_sel + max_show - 1) % max_show;
                    if (pressed & SCE_CTRL_DOWN) st.modal_sel = (st.modal_sel + 1) % max_show;
                    if ((pressed & BTN_OK) && require_closed_game(&st)) {
                        st.confirm_action = VCS_CONFIRM_RESTORE_LOCAL_BACKUP;
                        st.confirm_target_idx = st.modal_sel;
                        st.modal = VCS_MODAL_CONFIRM;
                        st.modal_sel = 0;
                        snprintf(st.modal_title, sizeof(st.modal_title), "确认恢复本机回滚备份");
                        snprintf(st.modal_body, sizeof(st.modal_body), "确定将本机存档回滚到 %s ？",
                                 st.local_backups[st.confirm_target_idx].filename);
                    }
                }
                if (pressed & BTN_CANCEL) { st.modal = VCS_MODAL_MENU; st.modal_sel = 1; }
            } else if (st.modal == VCS_MODAL_SETTINGS) {
                if (pressed & SCE_CTRL_UP)   st.modal_sel = (st.modal_sel + 4) % 5;
                if (pressed & SCE_CTRL_DOWN) st.modal_sel = (st.modal_sel + 1) % 5;
                if (pressed & BTN_OK) {
                    handle_settings_enter(&st);
                    flush_input_state(&old_pad, &prev_touching);
                }
                if (pressed & BTN_CANCEL) {
                    st.modal = (st.screen == VCS_SCREEN_GAME_SYNC) ? VCS_MODAL_MENU : VCS_MODAL_NONE;
                    st.modal_sel = 2;
                    if (st.screen == VCS_SCREEN_GAME_SYNC && !st.remote_checked)
                        start_job(&st,JOB_QUERY);
                }
            }
        } else if (st.screen == VCS_SCREEN_GAME_SYNC) {
            if (pressed & (SCE_CTRL_UP | SCE_CTRL_DOWN)) {
                st.action_sel = 1 - st.action_sel;
            } else if (pressed & BTN_OK) {
                trigger_action(&st, st.action_sel);
            } else if (pressed & SCE_CTRL_TRIANGLE) {
                st.modal = VCS_MODAL_MENU;
                st.modal_sel = 0;
            } else if (pressed & SCE_CTRL_SQUARE) {
                start_job(&st,JOB_QUERY);
                flush_input_state(&old_pad, &prev_touching);
            } else if (pressed & BTN_CANCEL) {
                if (st.direct_launch_mode) {
                    st.should_exit = 1;
                } else {
                    vcs_ui_free_cur_icon(&st);
                    st.screen = VCS_SCREEN_GAME_LIST;
                    scan_games(&st);
                    if (st.game_sel >= st.game_count) st.game_sel = st.game_scroll = 0;
                    flush_input_state(&old_pad, &prev_touching);
                }
            }
        } else { /* VCS_SCREEN_GAME_LIST */
            if (st.game_count > 0) {
                if (pressed & SCE_CTRL_UP) {
                    if (st.game_sel > 0) st.game_sel--;
                    if (st.game_sel < st.game_scroll) st.game_scroll = st.game_sel;
                } else if (pressed & SCE_CTRL_DOWN) {
                    if (st.game_sel + 1 < st.game_count) st.game_sel++;
                    if (st.game_sel >= st.game_scroll + 6) st.game_scroll = st.game_sel - 5;
                } else if (pressed & BTN_OK) {
                    enter_game_sync(&st, st.games[st.game_sel].title_id);
                    flush_input_state(&old_pad, &prev_touching);
                }
            }
            if (pressed & SCE_CTRL_TRIANGLE) {
                st.modal = VCS_MODAL_SETTINGS;
                st.modal_sel = 0;
            } else if (pressed & SCE_CTRL_SQUARE) {
                scan_games(&st);
                st.game_sel = 0;
                st.game_scroll = 0;
                flush_input_state(&old_pad, &prev_touching);
            } else if (pressed & BTN_CANCEL) {
                st.modal = VCS_MODAL_CONFIRM;
                st.modal_sel = 0; /* Default to Cancel so spammed X never exits accidentally */
                st.confirm_action = VCS_CONFIRM_EXIT;
                snprintf(st.modal_title, sizeof(st.modal_title), "退出 VitaCloudSave");
                snprintf(st.modal_body, sizeof(st.modal_body), "确定要退出应用程序吗？");
            }
        }

        vcs_ui_render(&st);
    }

    vcs_ui_term(&st);
    vcs_net_term();
    sceAppUtilShutdown();
    sceKernelExitProcess(0);
    return 0;
}
