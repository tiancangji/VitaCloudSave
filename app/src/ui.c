#include "ui.h"
#include "../../modules/history_time.h"

#include <psp2/apputil.h>
#include <psp2/rtc.h>
#include <psp2/system_param.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#define SCREEN_W 960
#define SCREEN_H 544

/* Sony PS Vita Online Storage palette (ABGR in vita2d RGBA8 macro) */
#define COL_WHITE         RGBA8(255, 255, 255, 255)
#define COL_TEXT_SUB      RGBA8(205, 228, 255, 255)
#define COL_TEXT_DIM      RGBA8(150, 185, 225, 255)
#define COL_GOLD          RGBA8(255, 206,  42, 255)
#define COL_GOLD_BG       RGBA8(215, 160,  15, 230)
#define COL_CYAN_GLOW     RGBA8( 82, 210, 255, 255)
#define COL_CARD_BG       RGBA8(  8,  34,  78, 175)
#define COL_CARD_BORDER   RGBA8(110, 180, 255, 110)
#define COL_BTN_BG        RGBA8( 16,  58, 128, 205)
#define COL_BTN_SEL       RGBA8( 28, 118, 220, 240)
#define COL_BTN_DISABLED  RGBA8( 20,  40,  75, 130)
#define COL_GREEN         RGBA8( 72, 224, 138, 255)
#define COL_AMBER         RGBA8(255, 192,  64, 255)
#define COL_RED           RGBA8(255, 102, 102, 255)
#define COL_MODAL_SCRIM   RGBA8(  2,  10,  28, 190)
#define COL_MODAL_BG      RGBA8( 11,  38,  84, 245)

static vita2d_pvf *g_font = NULL;
static int         g_in_render = 0;

static int in_latin_group(unsigned int c) {
    return c < 0x0250;
}

static int in_kana_group(unsigned int c) {
    return (c >= 0x3040 && c <= 0x30FF) || (c >= 0xFF60 && c <= 0xFF9F);
}

void vcs_fmt_size(uint64_t bytes, char *out, size_t cap) {
    if (bytes >= 1024ULL * 1024ULL) {
        snprintf(out, cap, "%.2f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        snprintf(out, cap, "%.1f KB", (double)bytes / 1024.0);
    } else {
        snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    }
}

void vcs_fmt_time(time_t t, char *out, size_t cap) {
    if (t <= 0) {
        snprintf(out, cap, "--");
        return;
    }
    SceDateTime dt;
    SceRtcTick u,l;
    if (sceRtcSetTime_t(&dt,t)>=0 && sceRtcGetTick(&dt,&u)>=0 &&
        sceRtcConvertUtcToLocalTime(&u,&l)>=0 && sceRtcSetTick(&dt,&l)>=0) {
        snprintf(out, cap, "%04d/%02d/%02d %02d:%02d",
                 dt.year, dt.month, dt.day, dt.hour, dt.minute);
    } else {
        snprintf(out, cap, "--");
    }
}

int vcs_ui_init(VcsAppState *st) {
    vita2d_init();
    vita2d_set_clear_color(RGBA8(8, 36, 92, 255));

    vita2d_system_pvf_config font_cfg[3] = {
        { SCE_PVF_LANGUAGE_LATIN, in_latin_group },
        { SCE_PVF_LANGUAGE_J,     in_kana_group  },
        { SCE_PVF_LANGUAGE_C,     NULL           },
    };
    g_font = vita2d_load_system_pvf(3, font_cfg);
    if (!g_font) {
        g_font = vita2d_load_default_pvf();
    }

    int enter_btn = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &enter_btn);
    st->enter_is_circle = (enter_btn == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE) ? 1 : 0;

    return g_font != NULL;
}

void vcs_ui_free_cur_icon(VcsAppState *st) {
    if (st->cur_icon) {
        vita2d_wait_rendering_done();
        vita2d_free_texture(st->cur_icon);
        st->cur_icon = NULL;
    }
}

void vcs_ui_term(VcsAppState *st) {
    vita2d_wait_rendering_done();
    if (st->cur_icon) {
        vita2d_free_texture(st->cur_icon);
        st->cur_icon = NULL;
    }
    if (g_font) {
        vita2d_free_pvf(g_font);
        g_font = NULL;
    }
    vita2d_fini();
}

void vcs_ui_load_cur_icon(VcsAppState *st) {
    vcs_ui_free_cur_icon(st);
    if (st->cur_game.icon_path[0]) {
        st->cur_icon = vita2d_load_PNG_file(st->cur_game.icon_path);
    }
}

static void draw_box_outline(float x, float y, float w, float h, float t, unsigned int col) {
    vita2d_draw_rectangle(x, y, w, t, col);
    vita2d_draw_rectangle(x, y + h - t, w, t, col);
    vita2d_draw_rectangle(x, y, t, h, col);
    vita2d_draw_rectangle(x + w - t, y, t, h, col);
}

static void draw_text(float x, float y, unsigned int col, float scale, const char *txt) {
    if (g_font && txt)
        vita2d_pvf_draw_text(g_font, (int)x, (int)y, col, scale, txt);
}

static void draw_text_center(float cx, float y, unsigned int col, float scale, const char *txt) {
    if (!g_font || !txt)
        return;
    int w = vita2d_pvf_text_width(g_font, scale, txt);
    vita2d_pvf_draw_text(g_font, (int)(cx - w * 0.5f), (int)y, col, scale, txt);
}

static void draw_text_right(float rx, float y, unsigned int col, float scale, const char *txt) {
    if (!g_font || !txt)
        return;
    int w = vita2d_pvf_text_width(g_font, scale, txt);
    vita2d_pvf_draw_text(g_font, (int)(rx - w), (int)y, col, scale, txt);
}

/* Official PS Vita deep sapphire gradient + animated translucent silk waves */
static void draw_vita_wave_bg(float t) {
    const int bands = 32;
    float bh = (float)SCREEN_H / bands;
    for (int i = 0; i < bands; i++) {
        float k = (float)i / (float)(bands - 1);
        int r = (int)(7  + k * 20);
        int g = (int)(32 + k * 76);
        int b = (int)(88 + k * 114);
        vita2d_draw_rectangle(0, i * bh, SCREEN_W, bh + 1.0f, RGBA8(r, g, b, 255));
    }

    /* 3 gentle PS Vita-style translucent wave ribbons */
    const int step = 12;
    for (int w = 0; w < 3; w++) {
        float base_y = 190.0f + w * 95.0f;
        float amp    = 24.0f + w * 8.0f;
        float freq   = 0.0055f + w * 0.0014f;
        float speed  = 0.55f + w * 0.25f;
        float thick  = 46.0f + w * 14.0f;
        unsigned int col = (w == 0) ? RGBA8(130, 210, 255, 22)
                         : (w == 1) ? RGBA8( 90, 185, 255, 18)
                                    : RGBA8(170, 230, 255, 15);
        for (int x = 0; x < SCREEN_W; x += step) {
            float y = base_y + sinf(x * freq + t * speed + w * 1.7f) * amp
                             + cosf(x * freq * 0.5f - t * speed * 0.7f) * (amp * 0.4f);
            vita2d_draw_rectangle((float)x, y, (float)step + 0.5f, thick, col);
        }
    }
}

static void draw_top_bar(const VcsAppState *st) {
    vita2d_draw_rectangle(0, 0, SCREEN_W, 46, RGBA8(4, 18, 46, 175));
    vita2d_draw_rectangle(0, 46, SCREEN_W, 1, RGBA8(130, 200, 255, 95));

    /* Gold PS+ style emblem */
    vita2d_draw_fill_circle(28, 23, 12, COL_GOLD_BG);
    draw_text_center(28, 30, RGBA8(18, 28, 48, 255), 1.15f, "+");
    draw_text(48, 30, COL_WHITE, 1.05f, "在线存储空间");

    /* Right status: WebDAV host + live clock */
    int ready = vcs_config_is_ready(&st->cfg);
    vita2d_draw_fill_circle(SCREEN_W - 210, 23, 5, ready ? COL_GREEN : COL_AMBER);
    char provider[28]="未配置账号";
    if (ready) {
        const char *host=strstr(st->cfg.webdav_url,"://");
        host=host ? host+3 : "";
        snprintf(provider,sizeof(provider),"%.16s",host);
        char *slash=strchr(provider,'/');
        if (slash) *slash=0;
    }
    draw_text_right(SCREEN_W-106,29,COL_TEXT_SUB,0.82f,provider);

    SceDateTime dt;
    char clock_buf[16] = "";
    if (sceRtcGetCurrentClockLocalTime(&dt) >= 0) {
        snprintf(clock_buf, sizeof(clock_buf), "%02d:%02d", dt.hour, dt.minute);
    }
    draw_text_right(SCREEN_W - 20, 30, COL_WHITE, 0.95f, clock_buf);
}

static void draw_bottom_bar(const VcsAppState *st) {
    vita2d_draw_rectangle(0, SCREEN_H - 42, SCREEN_W, 42, RGBA8(4, 18, 46, 185));
    vita2d_draw_rectangle(0, SCREEN_H - 42, SCREEN_W, 1, RGBA8(130, 200, 255, 90));

    const char *ok_sym   = st->enter_is_circle ? "○" : "×";
    const char *back_sym = st->enter_is_circle ? "×" : "○";
    char bar[256];

    if (st->modal != VCS_MODAL_NONE) {
        if (st->modal == VCS_MODAL_MESSAGE) {
            snprintf(bar, sizeof(bar), "%s 关闭", ok_sym);
        } else {
            snprintf(bar, sizeof(bar), "%s 确定      %s 返回", ok_sym, back_sym);
        }
    } else if (st->screen == VCS_SCREEN_GAME_SYNC) {
        const char *back_lbl = st->direct_launch_mode ? "退出" : "返回列表";
        snprintf(bar, sizeof(bar), "%s 确定      %s %s      △ 历史版本与设置      □ 刷新云端",
                 ok_sym, back_sym, back_lbl);
    } else {
        snprintf(bar, sizeof(bar), "%s 打开游戏云存档      %s 退出      △ 云端设置      □ 重新扫描",
                 ok_sym, back_sym);
    }
    draw_text_center(SCREEN_W * 0.5f, SCREEN_H - 14, COL_TEXT_SUB, 0.90f, bar);
}

static void draw_game_list_screen(const VcsAppState *st) {
    draw_text(34, 82, COL_WHITE, 1.15f, "选择要同步云存档的游戏");
    draw_text(34,106,COL_TEXT_DIM,0.82f,st->game_overflow ?
        "游戏超过 256 个，未列出的游戏请从 LiveArea 的 PS+ 打开" :
        "也可以点游戏 LiveArea 顶部的 PS+ 直接打开同步页");

    if (st->game_count == 0) {
        vita2d_draw_rectangle(140, 180, 680, 140, COL_CARD_BG);
        draw_box_outline(140, 180, 680, 140, 1.5f, COL_CARD_BORDER);
        draw_text_center(SCREEN_W * 0.5f, 240, COL_WHITE, 1.05f, "未在 ux0:user/00/savedata/ 发现本地游戏存档");
        draw_text_center(SCREEN_W * 0.5f, 275, COL_TEXT_SUB, 0.88f, "请先启动至少一款游戏创建存档，或按 △ 配置 WebDAV 账号");
        return;
    }

    const int visible = 6;
    const float list_x = 34.0f;
    const float list_y = 124.0f;
    const float row_h  = 58.0f;
    const float row_w  = SCREEN_W - 68.0f;

    for (int i = 0; i < visible; i++) {
        int idx = st->game_scroll + i;
        if (idx >= st->game_count)
            break;

        const VcsGameInfo *g = &st->games[idx];
        float y = list_y + i * row_h;
        int sel = (idx == st->game_sel);

        vita2d_draw_rectangle(list_x, y, row_w, row_h - 6, sel ? COL_BTN_SEL : COL_CARD_BG);
        draw_box_outline(list_x, y, row_w, row_h - 6, sel ? 2.0f : 1.0f,
                         sel ? COL_CYAN_GLOW : COL_CARD_BORDER);

        draw_text(list_x + 18, y + 25, COL_WHITE, 0.98f, g->title);

        char sub[128], sz[32], tm[32];
        vcs_fmt_size(g->local_size, sz, sizeof(sz));
        vcs_fmt_time(g->local_mtime, tm, sizeof(tm));
        snprintf(sub, sizeof(sub), "%s   ·   %s (%d 个文件)   ·   %s", g->title_id, sz, g->local_file_count, tm);
        draw_text(list_x + 18, y + 45, sel ? COL_WHITE : COL_TEXT_DIM, 0.78f, sub);

        if (g->is_running) {
            draw_text_right(list_x + row_w - 18, y + 32, COL_AMBER, 0.85f, g->is_running<0 ? "状态未知" : "后台运行中");
        }
    }
}

static void draw_game_sync_screen(const VcsAppState *st) {
    const VcsGameInfo *g = &st->cur_game;

    /* 1. Game Header Card */
    const float hx = 36, hy = 62, hw = SCREEN_W - 72, hh = 112;
    vita2d_draw_rectangle(hx, hy, hw, hh, COL_CARD_BG);
    draw_box_outline(hx, hy, hw, hh, 1.5f, COL_CARD_BORDER);

    if (st->cur_icon) {
        float iw = (float)vita2d_texture_get_width(st->cur_icon);
        float ih = (float)vita2d_texture_get_height(st->cur_icon);
        float sx = 86.0f / (iw > 0 ? iw : 128.0f);
        float sy = 86.0f / (ih > 0 ? ih : 128.0f);
        vita2d_draw_texture_scale(st->cur_icon, hx + 16, hy + 13, sx, sy);
        draw_box_outline(hx + 15, hy + 12, 88, 88, 1.5f, RGBA8(255, 255, 255, 160));
    } else {
        vita2d_draw_rectangle(hx + 16, hy + 13, 86, 86, RGBA8(22, 74, 150, 220));
        draw_box_outline(hx + 16, hy + 13, 86, 86, 1.5f, COL_CYAN_GLOW);
        draw_text_center(hx + 59, hy + 62, COL_WHITE, 0.88f, "PSV");
    }

    draw_text(hx + 120, hy + 42, COL_WHITE, 1.22f, g->title);

    /* TitleID pill */
    vita2d_draw_rectangle(hx + 120, hy + 56, 118, 24, RGBA8(20, 92, 185, 200));
    draw_text_center(hx + 179, hy + 74, COL_WHITE, 0.80f, g->title_id);

    if (g->is_running) {
        vita2d_draw_rectangle(hx + 250, hy + 56, 460, 24, RGBA8(165, 95, 10, 220));
        draw_text(hx + 260, hy + 74, COL_WHITE, 0.80f, g->is_running<0 ? "无法确认游戏状态，请关闭游戏并刷新" : "注意：该游戏正在后台运行，请先关闭游戏再上传或下载");
    } else {
        draw_text(hx + 250, hy + 74, COL_TEXT_DIM, 0.82f, "存档格式：解密明文 ZIP（跨机 / 跨号 / Vita3K 互通）");
    }

    /* 2. Side-by-side Local vs Cloud Comparison Cards */
    const float cy = 190, ch = 152, cw = 432;
    const float lx = 36, rx = SCREEN_W - 36 - cw;

    /* Left: Local PS Vita Save */
    vita2d_draw_rectangle(lx, cy, cw, ch, COL_CARD_BG);
    draw_box_outline(lx, cy, cw, ch, 1.5f, COL_CARD_BORDER);
    draw_text(lx + 20, cy + 32, COL_CYAN_GLOW, 1.02f, "本机保存数据（PS Vita）");
    vita2d_draw_rectangle(lx + 20, cy + 44, cw - 40, 1, RGBA8(130, 200, 255, 80));

    if (g->has_local_save) {
        char sz[32], tm[32], line[96];
        vcs_fmt_size(g->local_size, sz, sizeof(sz));
        vcs_fmt_time(g->local_mtime, tm, sizeof(tm));

        snprintf(line, sizeof(line), "修改时间：%s", tm);
        draw_text(lx + 20, cy + 78, COL_WHITE, 0.92f, line);

        snprintf(line, sizeof(line), "数据大小：%s（共 %d 个文件）", sz, g->local_file_count);
        draw_text(lx + 20, cy + 108, COL_TEXT_SUB, 0.88f, line);

        draw_text(lx + 20, cy + 136, COL_GREEN, 0.82f, "状态：本机存档就绪");
    } else {
        draw_text(lx + 20, cy + 88, COL_AMBER, 0.95f, "本机尚未创建该游戏的存档");
        draw_text(lx + 20, cy + 120, COL_TEXT_DIM, 0.80f, "如从未运行过，请先启动一次游戏到标题画面");
    }

    /* Right: Cloud Save */
    vita2d_draw_rectangle(rx, cy, cw, ch, COL_CARD_BG);
    draw_box_outline(rx, cy, cw, ch, 1.5f, COL_CARD_BORDER);
    draw_text(rx + 20, cy + 32, COL_GOLD, 1.02f, "云端保存数据（WebDAV / WebDAV）");
    vita2d_draw_rectangle(rx + 20, cy + 44, cw - 40, 1, RGBA8(130, 200, 255, 80));

    if (!st->remote_checked) {
        draw_text(rx + 20, cy + 92, COL_TEXT_SUB, 0.95f, "正在连接云端查询存档状态...");
    } else if (!st->remote_ok) {
        draw_text(rx + 20, cy + 84, COL_RED, 0.92f, "云端查询失败");
        draw_text(rx + 20, cy + 114, COL_TEXT_SUB, 0.78f, st->remote_err);
    } else if (!st->remote_info.exists) {
        draw_text(rx + 20, cy + 84, COL_TEXT_SUB, 0.95f, "云端暂无该游戏的存档");
        draw_text(rx + 20, cy + 116, COL_TEXT_DIM, 0.82f, "选择下方「上传保存数据」即可创建首个云存档");
    } else {
        char sz[32], tm[32], line[128];
        vcs_fmt_size(st->remote_info.size, sz, sizeof(sz));
        if (st->remote_info.utc) vcs_fmt_time(st->remote_info.updated_at, tm, sizeof(tm));
        else snprintf(tm,sizeof(tm),"旧版时区未知");

        snprintf(line, sizeof(line), "上传时间：%s", tm);
        draw_text(rx + 20, cy + 76, COL_WHITE, 0.92f, line);

        snprintf(line, sizeof(line), "压缩体积：%s  ·  来源：%s", sz,
                 st->remote_info.device[0] ? st->remote_info.device : "PSVita");
        draw_text(rx + 20, cy + 104, COL_TEXT_SUB, 0.86f, line);

        /* Newness comparison badge */
        const char *badge = "时间相近";
        unsigned int bcol = COL_GREEN;
        if (st->verified) badge="本次同步已验证";
        else if (!st->remote_info.utc) {
            badge="旧版时间";
            bcol=COL_TEXT_SUB;
        } else if (!g->has_local_save || st->remote_info.updated_at > g->local_mtime + 10) {
            badge = "云端较新";
            bcol = COL_AMBER;
        } else if (g->local_mtime > st->remote_info.updated_at + 10) {
            badge = "本机较新";
            bcol = COL_CYAN_GLOW;
        }
        if (st->cloud_history_count<0) snprintf(line,sizeof(line),"对比：%s   ·   历史查询失败",badge);
        else snprintf(line, sizeof(line), "对比：%s   ·   历史快照：%d / %d 份",
                 badge, st->cloud_history_count, st->cfg.max_history);
        draw_text(rx + 20, cy + 134, bcol, 0.84f, line);
    }

    /* 3. Two Official-Style Action Buttons */
    const float bx = 130, bw = SCREEN_W - 260, bh = 56;
    const float by0 = 362, by1 = 428;

    int can_upload   = st->remote_ok && g->local_file_count && !st->restore_status && g->has_local_save && !g->is_running && vcs_config_is_ready(&st->cfg);
    int can_download = st->remote_ok && st->remote_info.exists && !g->is_running && vcs_config_is_ready(&st->cfg);

    float pulse = 0.7f + 0.3f * sinf(st->anim_time * 4.5f);
    unsigned int glow = RGBA8(90, 215, 255, (int)(170 + 85 * pulse));

    /* Button 0: Upload */
    int sel0 = (st->action_sel == 0);
    unsigned int bg0 = !can_upload ? COL_BTN_DISABLED : (sel0 ? COL_BTN_SEL : COL_BTN_BG);
    vita2d_draw_rectangle(bx, by0, bw, bh, bg0);
    draw_box_outline(bx, by0, bw, bh, sel0 ? 2.5f : 1.0f, sel0 ? glow : COL_CARD_BORDER);
    draw_text_center(SCREEN_W * 0.5f, by0 + 36, can_upload ? COL_WHITE : COL_TEXT_DIM, 1.08f,
                     "↑   上传保存数据   （PS Vita  →  云端）");

    /* Button 1: Download */
    int sel1 = (st->action_sel == 1);
    unsigned int bg1 = !can_download ? COL_BTN_DISABLED : (sel1 ? COL_BTN_SEL : COL_BTN_BG);
    vita2d_draw_rectangle(bx, by1, bw, bh, bg1);
    draw_box_outline(bx, by1, bw, bh, sel1 ? 2.5f : 1.0f, sel1 ? glow : COL_CARD_BORDER);
    draw_text_center(SCREEN_W * 0.5f, by1 + 36, can_download ? COL_WHITE : COL_TEXT_DIM, 1.08f,
                     "↓   下载保存数据   （云端  →  PS Vita）");
}

static void draw_modal(const VcsAppState *st) {
    if (st->modal == VCS_MODAL_NONE)
        return;

    vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, COL_MODAL_SCRIM);

    if (st->modal == VCS_MODAL_MENU) {
        const float mx = 220, my = 125, mw = 520, mh = 290;
        vita2d_draw_rectangle(mx, my, mw, mh, COL_MODAL_BG);
        draw_box_outline(mx, my, mw, mh, 2.0f, COL_CYAN_GLOW);
        draw_text_center(SCREEN_W * 0.5f, my + 38, COL_WHITE, 1.12f, "历史版本与云端设置");

        const char *opts[3] = {
            "云端历史快照恢复（最近 5 份）",
            "本机回滚备份恢复（覆盖前自动备份）",
            "WebDAV 云端账号与服务器设置"
        };
        for (int i = 0; i < 3; i++) {
            float ry = my + 68 + i * 64;
            int sel = (st->modal_sel == i);
            vita2d_draw_rectangle(mx + 24, ry, mw - 48, 52, sel ? COL_BTN_SEL : COL_BTN_BG);
            draw_box_outline(mx + 24, ry, mw - 48, 52, sel ? 2.0f : 1.0f,
                             sel ? COL_CYAN_GLOW : COL_CARD_BORDER);
            draw_text(mx + 42, ry + 34, COL_WHITE, 0.96f, opts[i]);
        }
    } else if (st->modal == VCS_MODAL_CLOUD_HISTORY) {
        const float mx = 140, my = 84, mw = 680, mh = 376;
        vita2d_draw_rectangle(mx, my, mw, mh, COL_MODAL_BG);
        draw_box_outline(mx, my, mw, mh, 2.0f, COL_CYAN_GLOW);
        draw_text_center(SCREEN_W * 0.5f, my + 38, COL_WHITE, 1.10f, "选择要恢复的云端历史快照");

        if (st->cloud_history_count < 0) {
            draw_text_center(SCREEN_W*0.5f,my+190,COL_TEXT_SUB,0.92f,"历史查询失败，请检查网络或 PROPFIND 权限");
        } else if (st->cloud_history_count == 0) {
            draw_text_center(SCREEN_W * 0.5f, my + 190, COL_TEXT_SUB, 0.98f, "云端暂无历史快照");
        } else {
            int first = st->modal_sel / 5 * 5;
            for (int i = first; i < first + 5 && i < st->cloud_history_count; i++) {
                float ry = my + 66 + (i - first) * 56;
                int sel = (st->modal_sel == i);
                vita2d_draw_rectangle(mx + 24, ry, mw - 48, 48, sel ? COL_BTN_SEL : COL_BTN_BG);
                draw_box_outline(mx + 24, ry, mw - 48, 48, sel ? 2.0f : 1.0f,
                                 sel ? COL_CYAN_GLOW : COL_CARD_BORDER);

                char sz[32], line[160];
                vcs_fmt_size(st->cloud_history[i].size, sz, sizeof(sz));
                char when[64];
                vcs_history_time(&st->cloud_history[i],when,sizeof(when));
                snprintf(line,sizeof(line),"%d.  %s   (%s)",i+1,when,sz);
                draw_text(mx + 40, ry + 31, COL_WHITE, 0.92f, line);
            }
        }
    } else if (st->modal == VCS_MODAL_LOCAL_BACKUPS) {
        const float mx = 140, my = 84, mw = 680, mh = 376;
        vita2d_draw_rectangle(mx, my, mw, mh, COL_MODAL_BG);
        draw_box_outline(mx, my, mw, mh, 2.0f, COL_CYAN_GLOW);
        draw_text_center(SCREEN_W * 0.5f, my + 38, COL_WHITE, 1.10f, "选择要回滚的本机自动备份");

        if (st->local_backup_count == 0) {
            draw_text_center(SCREEN_W * 0.5f, my + 190, COL_TEXT_SUB, 0.98f, "本机暂无回滚备份（首次下载覆盖时会自动创建）");
        } else {
            int first = st->modal_sel / 5 * 5;
            for (int i = first; i < first + 5 && i < st->local_backup_count; i++) {
                float ry = my + 66 + (i - first) * 56;
                int sel = (st->modal_sel == i);
                vita2d_draw_rectangle(mx + 24, ry, mw - 48, 48, sel ? COL_BTN_SEL : COL_BTN_BG);
                draw_box_outline(mx + 24, ry, mw - 48, 48, sel ? 2.0f : 1.0f,
                                 sel ? COL_CYAN_GLOW : COL_CARD_BORDER);

                char sz[32], line[160];
                vcs_fmt_size(st->local_backups[i].size, sz, sizeof(sz));
                snprintf(line, sizeof(line), "%d.  %s   (%s)", i + 1, st->local_backups[i].filename, sz);
                draw_text(mx + 40, ry + 31, COL_WHITE, 0.92f, line);
            }
        }
    } else if (st->modal == VCS_MODAL_SETTINGS) {
        const float mx = 110, my = 72, mw = 740, mh = 404;
        vita2d_draw_rectangle(mx, my, mw, mh, COL_MODAL_BG);
        draw_box_outline(mx, my, mw, mh, 2.0f, COL_CYAN_GLOW);
        draw_text_center(SCREEN_W * 0.5f, my + 36, COL_WHITE, 1.10f, "WebDAV 云端设置（可按确定调出系统键盘修改）");

        char masked_pw[64];
        size_t plen = strlen(st->cfg.password);
        if (plen == 0)
            snprintf(masked_pw, sizeof(masked_pw), "(未设置)");
        else if (plen <= 4)
            snprintf(masked_pw, sizeof(masked_pw), "****");
        else
            snprintf(masked_pw, sizeof(masked_pw), "%.2s********%s", st->cfg.password, st->cfg.password + plen - 2);

        const char *labels[5] = {
            "服务器地址",
            "账号邮箱",
            "应用密码",
            "设备名称",
            "保存配置并测试云端连接"
        };
        const char *vals[5] = {
            st->cfg.webdav_url,
            st->cfg.username[0] ? st->cfg.username : "(未设置)",
            masked_pw,
            st->cfg.device_name,
            ""
        };

        for (int i = 0; i < 5; i++) {
            float ry = my + 60 + i * 62;
            int sel = (st->modal_sel == i);
            vita2d_draw_rectangle(mx + 24, ry, mw - 48, 52, sel ? COL_BTN_SEL : COL_BTN_BG);
            draw_box_outline(mx + 24, ry, mw - 48, 52, sel ? 2.0f : 1.0f,
                             sel ? COL_CYAN_GLOW : COL_CARD_BORDER);
            if (i < 4) {
                draw_text(mx + 40, ry + 33, COL_TEXT_SUB, 0.88f, labels[i]);
                draw_text_right(mx + mw - 40, ry + 33, COL_WHITE, 0.88f, vals[i]);
            } else {
                draw_text_center(SCREEN_W * 0.5f, ry + 34, COL_GREEN, 0.98f, labels[i]);
            }
        }
    } else if (st->modal == VCS_MODAL_CONFIRM) {
        const float mx = 160, my = 148, mw = 640, mh = 236;
        vita2d_draw_rectangle(mx, my, mw, mh, COL_MODAL_BG);
        draw_box_outline(mx, my, mw, mh, 2.0f, COL_AMBER);
        draw_text_center(SCREEN_W * 0.5f, my + 42, COL_AMBER, 1.12f, st->modal_title);
        draw_text_center(SCREEN_W * 0.5f, my + 104, COL_WHITE, 0.92f, st->modal_body);

        const char *btns[2] = { "取消", "确认执行" };
        for (int i = 0; i < 2; i++) {
            float bx = mx + 95 + i * 240;
            float by = my + 158;
            int sel = (st->modal_sel == i);
            vita2d_draw_rectangle(bx, by, 210, 48, sel ? COL_BTN_SEL : COL_BTN_BG);
            draw_box_outline(bx, by, 210, 48, sel ? 2.0f : 1.0f, sel ? COL_CYAN_GLOW : COL_CARD_BORDER);
            draw_text_center(bx + 105, by + 32, COL_WHITE, 0.96f, btns[i]);
        }
    } else if (st->modal == VCS_MODAL_MESSAGE) {
        const float mx = 160, my = 160, mw = 640, mh = 212;
        vita2d_draw_rectangle(mx, my, mw, mh, COL_MODAL_BG);
        draw_box_outline(mx, my, mw, mh, 2.0f, st->modal_is_error ? COL_RED : COL_GREEN);
        draw_text_center(SCREEN_W * 0.5f, my + 44, st->modal_is_error ? COL_RED : COL_GREEN, 1.15f, st->modal_title);
        draw_text_center(SCREEN_W * 0.5f, my + 108, COL_WHITE, 0.92f, st->modal_body);
        draw_text_center(SCREEN_W * 0.5f, my + 172, COL_TEXT_SUB, 0.88f,
                         st->enter_is_circle ? "按 ○ 键继续" : "按 × 键继续");
    }
}

static void draw_progress_overlay(const VcsAppState *st) {
    if (!st->show_progress)
        return;

    vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, COL_MODAL_SCRIM);
    const float mx = 180, my = 175, mw = 600, mh = 186;
    vita2d_draw_rectangle(mx, my, mw, mh, COL_MODAL_BG);
    draw_box_outline(mx, my, mw, mh, 2.0f, COL_CYAN_GLOW);

    draw_text_center(SCREEN_W * 0.5f, my + 44, COL_WHITE, 1.12f, st->progress_title);
    draw_text_center(SCREEN_W * 0.5f, my + 84, COL_TEXT_SUB, 0.90f, st->progress_stage);

    /* Progress bar track */
    const float px = mx + 44, py = my + 112, pw = mw - 88, ph = 20;
    vita2d_draw_rectangle(px, py, pw, ph, RGBA8(6, 22, 52, 230));
    draw_box_outline(px, py, pw, ph, 1.0f, COL_CARD_BORDER);

    float pct = st->progress_val;
    if (pct < 0.0f) pct = 0.0f;
    if (pct > 1.0f) pct = 1.0f;
    if (pct > 0.0f) {
        vita2d_draw_rectangle(px + 2, py + 2, (pw - 4) * pct, ph - 4, COL_CYAN_GLOW);
    }

    char stats[64];
    if (st->progress_speed_kbs > 1.0) {
        snprintf(stats, sizeof(stats), "%d%%   ·   %.1f KB/s", (int)(pct * 100.0f), st->progress_speed_kbs);
    } else {
        snprintf(stats, sizeof(stats), "%d%%", (int)(pct * 100.0f));
    }
    draw_text_center(SCREEN_W * 0.5f, my + 162, COL_WHITE, 0.88f, stats);
}

void vcs_ui_render(VcsAppState *st) {
    if (g_in_render)
        return;
    g_in_render = 1;
    st->anim_time += 1.0f / 60.0f;

    vita2d_start_drawing();
    vita2d_clear_screen();

    draw_vita_wave_bg(st->anim_time);
    draw_top_bar(st);

    if (st->screen == VCS_SCREEN_GAME_LIST)
        draw_game_list_screen(st);
    else
        draw_game_sync_screen(st);

    draw_bottom_bar(st);
    draw_modal(st);
    draw_progress_overlay(st);

    vita2d_end_drawing();
    vita2d_swap_buffers();
    g_in_render = 0;
}

void vcs_ui_render_progress(VcsAppState *st, float pct, double speed_kbs, const char *stage) {
    st->show_progress = 1;
    st->progress_val = pct;
    st->progress_speed_kbs = speed_kbs;
    if (stage)
        snprintf(st->progress_stage, sizeof(st->progress_stage), "%s", stage);
    vcs_ui_render(st);
}
