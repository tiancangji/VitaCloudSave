#include "../../modules/readback.h"
#include <psp2/net/netctl.h>
#include "webdav.h"
#include "pfs_save.h"

#include <curl/curl.h>
#include <psp2/io/fcntl.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/rtc.h>
#include "../../modules/upload_lock.h"
#include <psp2/sysmodule.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../modules/cloud_save.h"

static void *g_net_mem = NULL;
static int   g_net_ready = 0, g_ctl_owned = 0;

int vcs_net_init(void) {
    if (g_net_ready)
        return 0;

    sceSysmoduleLoadModule(SCE_SYSMODULE_NET);

    if (sceNetShowNetstat() == (int)SCE_NET_ERROR_ENOTINIT) {
        SceNetInitParam param;
        g_net_mem = malloc(1024 * 1024);
        if (!g_net_mem) return -1;
        param.memory = g_net_mem;
        param.size = 1024 * 1024;
        param.flags = 0;
        int res = sceNetInit(&param);
        if (res < 0) {
            vcs_log("sceNetInit failed: 0x%08X", (unsigned)res);
            free(g_net_mem);
            g_net_mem = NULL;
            return -1;
        }
    }
    g_ctl_owned = sceNetCtlInit() >= 0;
    if (curl_global_init(CURL_GLOBAL_ALL) != CURLE_OK) {
        if (g_ctl_owned) sceNetCtlTerm();
        if (g_net_mem) sceNetTerm();
        free(g_net_mem);
        g_net_mem = NULL;
        return -1;
    }
    g_net_ready = 1;
    return 0;
}

void vcs_net_term(void) {
    if (!g_net_ready)
        return;
    curl_global_cleanup();
    if (g_ctl_owned) sceNetCtlTerm();
    if (g_net_mem) sceNetTerm();
    free(g_net_mem);
    g_net_mem = NULL;
    g_net_ready = 0;
}

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} MemBuf;

static size_t mem_write_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    size_t total = size * nmemb;
    MemBuf *mb = (MemBuf *)ud;
    if (mb->len + total + 1 > mb->cap) {
        size_t new_cap = (mb->cap ? mb->cap * 2 : 4096);
        while (new_cap < mb->len + total + 1)
            new_cap *= 2;
        if (new_cap > 4 * 1024 * 1024)
            return 0;
        char *nb = (char *)realloc(mb->data, new_cap);
        if (!nb)
            return 0;
        mb->data = nb;
        mb->cap = new_cap;
    }
    memcpy(mb->data + mb->len, ptr, total);
    mb->len += total;
    mb->data[mb->len] = '\0';
    return total;
}

typedef struct {
    VcsProgressFn cb;
    void         *ud;
    const char   *stage;
    int           is_upload;
    uint64_t      start_tick;
    uint64_t      last_ui_tick;
} CurlProgCtx;

static int curl_xfer_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                        curl_off_t ultotal, curl_off_t ulnow) {
    CurlProgCtx *ctx = (CurlProgCtx *)clientp;
    if (!ctx || !ctx->cb)
        return 0;

    SceRtcTick now;
    sceRtcGetCurrentTick(&now);
    if (ctx->last_ui_tick != 0 && (now.tick - ctx->last_ui_tick) < 50000ULL /* 50ms */)
        return 0;
    ctx->last_ui_tick = now.tick;

    curl_off_t cur = ctx->is_upload ? ulnow : dlnow;
    curl_off_t tot = ctx->is_upload ? ultotal : dltotal;
    float pct = (tot > 0) ? (float)((double)cur / (double)tot) : 0.0f;
    if (pct < 0.0f) pct = 0.0f;
    if (pct > 1.0f) pct = 1.0f;

    double elapsed_s = (double)(now.tick - ctx->start_tick) / 1000000.0;
    double speed_kbs = (elapsed_s > 0.05) ? ((double)cur / 1024.0) / elapsed_s : 0.0;
    ctx->cb(pct, speed_kbs, ctx->stage, ctx->ud);
    return 0;
}

static CURL *make_curl_base(const VcsConfig *cfg, const char *full_url) {
    if (!g_net_ready || strncmp(full_url,"https://",8)) return NULL;
    CURL *c = curl_easy_init();
    if (!c)
        return NULL;

    static char userpwd[260];
    snprintf(userpwd, sizeof(userpwd), "%s:%s", cfg->username, cfg->password);

    curl_easy_setopt(c, CURLOPT_URL, full_url);
    curl_easy_setopt(c, CURLOPT_USERPWD, userpwd);
    curl_easy_setopt(c, CURLOPT_HTTPAUTH, (long)(CURLAUTH_BASIC | CURLAUTH_DIGEST));
    curl_easy_setopt(c, CURLOPT_USERAGENT, "VitaCloudSave/2.1.6 (PSVita)");
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 900L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(c, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);

    if (cfg->verify_ssl) {
        curl_easy_setopt(c, CURLOPT_CAINFO, VCS_CACERT_PATH);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    } else {
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    }
    return c;
}

static CURLcode dav_perform(CURL *c,const char *stage) {
    CURLcode rc=curl_easy_perform(c);
    long status=0;
    curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&status);
    vcs_log("[dav] %s http=%ld curl=%d",stage,status,(int)rc);
    return rc;
}

static void build_dav_url(const VcsConfig *cfg, const char *rel_path, char *out, size_t cap) {
    vcs_build_url(out, cap, cfg->webdav_url, cfg->remote_root, rel_path);
}

static int dav_mkcol(const VcsConfig *cfg, const char *rel_dir, long *out_http, char *err_buf, size_t err_cap) {
    char url[512];
    char dir[128] = {0};
    if (rel_dir && rel_dir[0]) snprintf(dir, sizeof(dir), "%s/", rel_dir);
    build_dav_url(cfg, dir, url, sizeof(url));

    CURL *c = make_curl_base(cfg, url);
    if (!c) {
        snprintf(err_buf, err_cap, "初始化 CURL 失败");
        return 0;
    }

    MemBuf mb = {0};
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "MKCOL");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);

    CURLcode rc = dav_perform(c, "MKCOL");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    free(mb.data);

    if (out_http)
        *out_http = code;

    if (rc != CURLE_OK) {
        snprintf(err_buf, err_cap, "网络连接失败: %s", (rc==CURLE_COULDNT_RESOLVE_HOST ? "域名解析失败" : rc==CURLE_COULDNT_CONNECT ? "服务器无法连接" : curl_easy_strerror(rc)));
        return 0;
    }
    /* 201 Created, 405 Method Not Allowed / 301 / 200 / 204 if already exists */
    if (code == 200 || code == 201 || code == 204 || code == 405)
        return 1;

    if (code == 401 || code == 403)
        snprintf(err_buf, err_cap, "认证失败 (HTTP %ld)：请检查 WebDAV 账号和应用密码", code);
    else
        snprintf(err_buf, err_cap, "创建云端目录失败 (HTTP %ld)", code);
    return 0;
}

static int dav_delete(const VcsConfig *cfg, const char *rel_path) {
    char url[512];
    build_dav_url(cfg, rel_path, url, sizeof(url));

    CURL *c = make_curl_base(cfg, url);
    if (!c)
        return 0;

    MemBuf mb = {0};
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "DELETE");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);

    CURLcode rc = dav_perform(c, "DELETE");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    free(mb.data);

    return (rc == CURLE_OK && (code == 200 || code == 204 || code == 404));
}

static int dav_put_buffer(const VcsConfig *cfg, const char *rel_path, const void *buf, size_t len,
                          const char *content_type, const char *condition, char *err_buf, size_t err_cap) {
    char url[512];
    build_dav_url(cfg, rel_path, url, sizeof(url));

    CURL *c = make_curl_base(cfg, url);
    if (!c) {
        snprintf(err_buf, err_cap, "初始化 CURL 失败");
        return 0;
    }

    struct curl_slist *hdrs = NULL;
    char ct_hdr[128];
    snprintf(ct_hdr, sizeof(ct_hdr), "Content-Type: %s", content_type);
    hdrs = curl_slist_append(hdrs, ct_hdr);
    struct curl_slist *all = hdrs && condition ? curl_slist_append(hdrs,condition) : hdrs;
    if (!all || curl_easy_setopt(c,CURLOPT_HTTPHEADER,all)!=CURLE_OK) {
        curl_slist_free_all(all ? all : hdrs);
        curl_easy_cleanup(c);
        snprintf(err_buf,err_cap,"无法设置写入条件");
        return 0;
    }
    hdrs=all;

    MemBuf mb = {0};
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "PUT");
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, buf);
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)len);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);

    CURLcode rc = dav_perform(c, condition ? "PUT conditional-meta" : "PUT metadata");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    free(mb.data);

    if (rc != CURLE_OK) {
        snprintf(err_buf, err_cap, "上传元数据失败: %s", (rc==CURLE_COULDNT_RESOLVE_HOST ? "域名解析失败" : rc==CURLE_COULDNT_CONNECT ? "服务器无法连接" : curl_easy_strerror(rc)));
        return 0;
    }
    if (code != 200 && code != 201 && code != 204) {
        snprintf(err_buf, err_cap, "上传元数据被拒 (HTTP %ld)", code);
        return 0;
    }
    return 1;
}

static int dav_put_file(const VcsConfig *cfg, const char *rel_path, const char *local_path, uint64_t file_size,
                        VcsProgressFn progress_cb, void *userdata, const char *stage,
                        char *err_buf, size_t err_cap) {
    FILE *f = fopen(local_path, "rb");
    if (!f) {
        snprintf(err_buf, err_cap, "无法打开待上传文件");
        return 0;
    }

    char url[512];
    build_dav_url(cfg, rel_path, url, sizeof(url));

    CURL *c = make_curl_base(cfg, url);
    if (!c) {
        fclose(f);
        snprintf(err_buf, err_cap, "初始化 CURL 失败");
        return 0;
    }

    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Content-Type: application/octet-stream");
    hdrs = curl_slist_append(hdrs, "Expect:"); /* Avoid 100-continue stalls */

    MemBuf mb = {0};
    CurlProgCtx pctx = {0};
    pctx.cb = progress_cb;
    pctx.ud = userdata;
    pctx.stage = stage;
    pctx.is_upload = 1;
    SceRtcTick t0;
    sceRtcGetCurrentTick(&t0);
    pctx.start_tick = t0.tick;

    curl_easy_setopt(c, CURLOPT_UPLOAD, 1L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_READDATA, f);
    curl_easy_setopt(c, CURLOPT_INFILESIZE_LARGE, (curl_off_t)file_size);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);
    if (progress_cb) {
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, curl_xfer_cb);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, &pctx);
    }

    CURLcode rc = dav_perform(c, "PUT zip");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    fclose(f);
    free(mb.data);

    if (rc != CURLE_OK) {
        snprintf(err_buf, err_cap, "上传失败: %s", (rc==CURLE_COULDNT_RESOLVE_HOST ? "域名解析失败" : rc==CURLE_COULDNT_CONNECT ? "服务器无法连接" : curl_easy_strerror(rc)));
        return 0;
    }
    if (code != 200 && code != 201 && code != 204) {
        snprintf(err_buf, err_cap, "服务器拒绝上传 (HTTP %ld)", code);
        return 0;
    }
    return 1;
}

static int dav_transfer(const char *method, const VcsConfig *cfg, const char *src_rel, const char *dst_rel) {
    char src_url[512], dst_url[512], dst_hdr[600];
    build_dav_url(cfg, src_rel, src_url, sizeof(src_url));
    build_dav_url(cfg, dst_rel, dst_url, sizeof(dst_url));
    if (!src_url[0] || !dst_url[0]) return 0;
    snprintf(dst_hdr, sizeof(dst_hdr), "Destination: %s", dst_url);

    CURL *c = make_curl_base(cfg, src_url);
    if (!c)
        return 0;

    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, dst_hdr);
    struct curl_slist *all = hdrs ? curl_slist_append(hdrs,
        vcs_no_overwrite(dst_rel) ? "Overwrite: F" : "Overwrite: T") : NULL;
    if (!all || curl_easy_setopt(c,CURLOPT_HTTPHEADER,all)!=CURLE_OK) {
        curl_slist_free_all(all ? all : hdrs);
        curl_easy_cleanup(c);
        return 0;
    }
    hdrs=all;

    MemBuf mb = {0};
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);

    CURLcode rc = dav_perform(c, strstr(dst_rel,"/owner.json") ? "MOVE owner" : strstr(dst_rel,"/history/") ? "MOVE history" : !strcmp(method,"MOVE") ? "MOVE metadata" : "COPY mirror");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    free(mb.data);

    return rc==CURLE_OK ? (int)code : 0;
}

static int dav_list_history(const VcsConfig *, const char *, VcsHistoryItem *, int);
int vcs_webdav_test(const VcsConfig *cfg, char *err_buf, size_t err_cap) {
    int netstate;
    if (sceNetCtlInetGetState(&netstate)==0 && netstate==SCE_NETCTL_STATE_DISCONNECTED) {
        snprintf(err_buf,err_cap,"网络不可用，请检查 Wi-Fi 连接"); return 0;
    }
    if (!vcs_config_is_ready(cfg)) {
        snprintf(err_buf, err_cap, "请先填写 WebDAV 账号与应用密码");
        return 0;
    }
    if (!dav_mkcol(cfg, "", NULL, err_buf, err_cap)) return 0;
    SceRtcTick now;
    if (sceRtcGetCurrentTick(&now) < 0) {
        snprintf(err_buf, err_cap, "无法获取系统时间");
        return 0;
    }
    char dir[48], src[64], dst[64], url[512];
    snprintf(dir, sizeof(dir), "vcs-test-%016llx", (unsigned long long)now.tick);
    long code = 0;
    if (!dav_mkcol(cfg, dir, &code, err_buf, err_cap)) return 0;
    if (code != 201) {
        snprintf(err_buf, err_cap, "无法新建测试目录 (HTTP %ld)", code);
        return 0;
    }
    snprintf(src, sizeof(src), "%s/test.tmp", dir);
    snprintf(dst, sizeof(dst), "%s/test.txt", dir);
    int ok = dav_put_buffer(cfg, src, dir, strlen(dir), "text/plain", NULL, err_buf, err_cap);
    if (ok && !vcs_transfer_ok(dav_transfer("MOVE", cfg, src, dst))) {
        ok = 0;
        snprintf(err_buf, err_cap, "无法移动测试文件，请检查 MOVE 支持");
    }
    if (ok) {
        build_dav_url(cfg, dst, url, sizeof(url));
        CURL *c = make_curl_base(cfg, url);
        ok = 0;
        if (c) {
            MemBuf mb = {0};
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);
            CURLcode rc = dav_perform(c, "GET test");
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
            ok = rc == CURLE_OK && code == 200 && mb.len == strlen(dir) &&
                 mb.data && !memcmp(mb.data, dir, mb.len);
            curl_easy_cleanup(c);
            free(mb.data);
        }
        if (!ok) snprintf(err_buf, err_cap, "无法读回并验证测试文件");
    }
    if (ok && dav_list_history(cfg,dir,NULL,0)<0) {
        snprintf(err_buf,err_cap,"无法列出云端目录，请检查 PROPFIND 权限");
        ok=0;
    }
    /* Only clean the unique collection we created with a 201 response. */
    if (!ok) dav_delete(cfg, src);
    dav_delete(cfg, dst);
    strcat(dir, "/");
    if (!dav_delete(cfg, dir)) {
        snprintf(err_buf, err_cap, "测试目录清理失败，请检查 %s", dir);
        return 0;
    }
    return ok;
}

static int dav_list_history(const VcsConfig *cfg, const char *title_id,
                            VcsHistoryItem *items, int max_items) {
    char url[512];
    char rel[128];
    snprintf(rel, sizeof(rel), items ? "%s/history/" : "%s/", title_id);
    build_dav_url(cfg, rel, url, sizeof(url));

    CURL *c = make_curl_base(cfg, url);
    if (!c)
        return -1;

    static const char prop_xml[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\" ?>"
        "<D:propfind xmlns:D=\"DAV:\">"
        "<D:prop><D:getcontentlength/><D:getlastmodified/></D:prop>"
        "</D:propfind>";

    struct curl_slist *hdrs = NULL;
    hdrs = curl_slist_append(hdrs, "Depth: 1");
    hdrs = curl_slist_append(hdrs, "Content-Type: application/xml; charset=utf-8");

    MemBuf mb = {0};
    curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, "PROPFIND");
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, prop_xml);
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)strlen(prop_xml));
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);

    CURLcode rc = dav_perform(c, "PROPFIND history");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);

    if (rc != CURLE_OK || code != 207 || !mb.data || strlen(mb.data)!=mb.len) {
        free(mb.data);
        return items && rc==CURLE_OK && code==404 ? 0 : -1;
    }

    int count = vcs_history_xml(mb.data,title_id,items,max_items);
    free(mb.data);
    return count;
}

static size_t meta_header(char *line,size_t size,size_t count,void *data) {
    VcsRemoteInfo *headers=data;
    vcs_meta_header(headers->etag,line,size*count);
    vcs_date_header(headers->modified,line,size*count);
    return size*count;
}

int vcs_webdav_fetch_status(const VcsConfig *cfg,
                            const char *title_id,
                            VcsRemoteInfo *out_info,
                            VcsHistoryItem *out_history,
                            int max_history,
                            int *out_history_count,
                            char *err_buf,
                            size_t err_cap) {
    memset(out_info, 0, sizeof(*out_info));
    if (out_history_count)
        *out_history_count = -1;

    int netstate;
    if (sceNetCtlInetGetState(&netstate)==0 && netstate==SCE_NETCTL_STATE_DISCONNECTED) {
        snprintf(err_buf,err_cap,"网络不可用，请检查 Wi-Fi 连接"); return 0;
    }
    if (!vcs_config_is_ready(cfg)) {
        snprintf(err_buf, err_cap, "未配置云端账号（按 △ 进入设置）");
        return 0;
    }

    if (out_history && max_history > 0 && out_history_count) {
        *out_history_count = dav_list_history(cfg, title_id, out_history, max_history);
    }

    char url[512];
    char rel[128];
    snprintf(rel, sizeof(rel), "%s/latest.meta.json", title_id);
    build_dav_url(cfg, rel, url, sizeof(url));

    CURL *c = make_curl_base(cfg, url);
    if (!c) {
        snprintf(err_buf, err_cap, "初始化 CURL 失败");
        return 0;
    }

    MemBuf mb = {0};
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);

    VcsRemoteInfo headers={0};
    if (curl_easy_setopt(c,CURLOPT_HEADERDATA,(void *)&headers)!=CURLE_OK ||
        curl_easy_setopt(c,CURLOPT_HEADERFUNCTION,meta_header)!=CURLE_OK) {
        curl_easy_cleanup(c);
        snprintf(err_buf,err_cap,"无法设置元数据回读");
        return 0;
    }
    CURLcode rc = dav_perform(c, "GET metadata");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);

    if (rc != CURLE_OK) {
        free(mb.data);
        snprintf(err_buf, err_cap, "连接云端失败: %s", (rc==CURLE_COULDNT_RESOLVE_HOST ? "域名解析失败" : rc==CURLE_COULDNT_CONNECT ? "服务器无法连接" : curl_easy_strerror(rc)));
        return 0;
    }

    if (code == 401 || code == 403) {
        free(mb.data);
        snprintf(err_buf, err_cap, "WebDAV 鉴权失败 (HTTP %ld)", code);
        return 0;
    }

    if (code != 404 && (code != 200 || !mb.data)) {
        free(mb.data);
        snprintf(err_buf, err_cap, "云端元数据不可用 (HTTP %d)", (int)code);
        return 0;
    }
    if (code==200 && !vcs_parse_meta(mb.data,mb.len,title_id,out_info)) {
        free(mb.data);
        snprintf(err_buf,err_cap,"云端元数据损坏或游戏不匹配，请检查历史快照");
        return 0;
    }
    if (code==200) {
        memcpy(out_info->etag,headers.etag,sizeof(out_info->etag));
        memcpy(out_info->modified,headers.modified,sizeof(out_info->modified));
    }
    free(mb.data);

    return 1;
}

static void json_escape(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 2 < cap; i++) {
        unsigned char ch = (unsigned char)src[i];
        if (ch == '"' || ch == '\\') {
            dst[j++] = '\\';
            dst[j++] = (char)ch;
        } else if (ch >= 0x20) {
            dst[j++] = (char)ch;
        }
    }
    dst[j] = '\0';
}

typedef struct {
    const VcsConfig *cfg;
    const char *path;
    uint64_t size;
    VcsProgressFn progress;
    void *ud;
    volatile int *cancel;
    char *err;
    size_t cap;
    int transfer_status;
    VcsClaim claim;
} UploadCtx;

static int inspect_owner(void *ctx) {
    UploadCtx *c=ctx;
    char url[512];
    build_dav_url(c->cfg,c->claim.path,url,sizeof(url));
    CURL *curl=make_curl_base(c->cfg,url);
    if (!curl) return 0;
    MemBuf mb={0};
    curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,mem_write_cb);
    curl_easy_setopt(curl,CURLOPT_WRITEDATA,&mb);
    CURLcode rc=dav_perform(curl,"GET owner");
    long code=0;
    curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&code);
    curl_easy_cleanup(curl);
    int state=vcs_owner_state(&c->claim,rc==CURLE_OK,(int)code,mb.data,mb.len);
    free(mb.data);
    if (state!=VCS_OWNER_MINE) vcs_log("[dav] owner state=%d",state);
    return state;
}

static int create_guard(void *ctx,const char *dir,int resume) {
    UploadCtx *c=ctx;
    long code=0;
    if (!dav_mkcol(c->cfg,dir,&code,c->err,c->cap)) return 0;
    return code==201 || resume ? 1 : -1;
}
static int remove_guard(void *ctx,const char *dir) {
    UploadCtx *c=ctx;
    return dav_delete(c->cfg,dir);
}
static int upload_owns(void *ctx) { return inspect_owner(ctx)==VCS_OWNER_MINE; }

static int upload_zip(void *ctx, const char *rel, int mirror) {
    UploadCtx *c = ctx;
    return dav_put_file(c->cfg, rel, c->path, c->size, mirror ? NULL : c->progress,
                        c->ud, "正在上传云端快照...", c->err, c->cap);
}

static int upload_meta(void *ctx, const char *rel, const char *json, size_t len, const char *condition) {
    UploadCtx *c = ctx;
    if (strstr(rel,"/latest.meta.json"))
        vcs_log("[dav] metadata PUT guard=%s",!condition ? "owner+double-read" :
               !strncmp(condition,"If-Match:",9) ? "etag" :
               !strncmp(condition,"If-Unmodified-Since:",20) ? "date" : "create");
    return dav_put_buffer(c->cfg, rel, json, len, "application/json", condition, c->err, c->cap);
}

static size_t verify_bytes(char *p,size_t size,size_t n,void *ctx) {
    return vcs_verify_feed(ctx,p,size*n) ? size*n : 0;
}
static int verify_upload(void *ctx,const char *rel) {
    UploadCtx *u=ctx;
    if (u->progress) u->progress(0.85f,0,"正在回读云端快照并核对 SHA-256",u->ud);
    char url[512];
    build_dav_url(u->cfg,rel,url,sizeof(url));
    CURL *c=make_curl_base(u->cfg,url);
    VcsReadback v;
    int ok=vcs_verify_init(&v,u->size) && c;
    if (ok) {
        long code=0;
        curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,verify_bytes);
        curl_easy_setopt(c,CURLOPT_WRITEDATA,&v);
        CURLcode rc=dav_perform(c, "GET verify");
        curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&code);
        ok=rc==CURLE_OK && code==200;
    }
    if (c) curl_easy_cleanup(c);
    ok=vcs_verify_finish(&v,rel,ok);
    if (!ok) snprintf(u->err,u->cap,"快照回读失败，未更新云端版本");
    return ok;
}
static int discard_upload(void *ctx,const char *rel) {
    UploadCtx *u=ctx;
    int ok=dav_delete(u->cfg,rel);
    if (!ok) snprintf(u->err,u->cap,"回读失败，未提交，历史中可能有未验证的快照");
    return ok;
}

static int upload_transfer(void *ctx, const char *method, const char *src, const char *dst) {
    UploadCtx *c = ctx;
    c->transfer_status=dav_transfer(method, c->cfg, src, dst);
    return c->transfer_status;
}

static int upload_fetch(void *ctx,const char *tid,VcsMetadata *info) {
    UploadCtx *c=ctx;
    return vcs_webdav_fetch_status(c->cfg,tid,info,NULL,0,NULL,c->err,c->cap);
}

int vcs_webdav_upload_save(const VcsConfig *cfg,
                           const char *title_id,
                           const char *title_name,
                           const char *local_zip_path,
                        const VcsRemoteInfo *expected,
                           uint64_t zip_size,
                           const char *sha256_hex,
                           int file_count,
                           VcsProgressFn progress_cb,
                           void *userdata,
                           char *err_buf,
                           size_t err_cap) {
    if (progress_cb)
        progress_cb(0.05f, 0.0, "正在准备云端目录...", userdata);

    char game_dir[64], hist_dir[80];
    snprintf(game_dir, sizeof(game_dir), "%s", title_id);
    snprintf(hist_dir, sizeof(hist_dir), "%s/history", title_id);

    if (!dav_mkcol(cfg, "", NULL, err_buf, err_cap))
        return 0;
    if (!dav_mkcol(cfg, game_dir, NULL, err_buf, err_cap))
        return 0;
    if (!dav_mkcol(cfg, hist_dir, NULL, err_buf, err_cap))
        return 0;

    SceDateTime dt;
    if (sceRtcGetCurrentClockUtc(&dt) < 0 || !vcs_hex_digest(sha256_hex) ||
        zip_size < 22 || zip_size > VCS_MAX_BYTES) {
        snprintf(err_buf, err_cap, "存档大小、校验值或系统时间无效");
        return 0;
    }
    char snapshot[128];
    snprintf(snapshot, sizeof(snapshot), "%04d%02d%02d_%02d%02d%02d_%s.zip",
             dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second, sha256_hex);
    time_t now_t = 0;
    if (sceRtcGetTime_t(&dt,&now_t)<0 || now_t<=0) {
        snprintf(err_buf,err_cap,"系统时钟无效"); return 0;
    }
    char esc_title[256], esc_dev[128];
    json_escape(title_name ? title_name : title_id, esc_title, sizeof(esc_title));
    json_escape(cfg->device_name, esc_dev, sizeof(esc_dev));

    char meta_json[1024];
    int mlen = snprintf(meta_json, sizeof(meta_json),
             "{\n"
             "  \"title_id\": \"%s\",\n"
             "  \"title\": \"%s\",\n"
             "  \"size\": %llu,\n"
             "  \"file_count\": %d,\n"
             "  \"sha256\": \"%s\",\n"
             "  \"snapshot\": \"%s\",\n"
             "  \"updated_at\": %lld,\n"
             "  \"time_basis\": \"UTC\",\n"
             "  \"device\": \"%s\"\n"
             "}\n",
             title_id, esc_title,
             (unsigned long long)zip_size,
             file_count,
             sha256_hex, snapshot,
             (long long)now_t,
             esc_dev);

    if (mlen <= 0 || (size_t)mlen >= sizeof(meta_json)) {
        snprintf(err_buf, err_cap, "元数据过长");
        return 0;
    }
    UploadCtx ctx = {cfg, local_zip_path, zip_size, progress_cb, userdata,
                     NULL, err_buf, err_cap, 0, {{0},{0}}};
    VcsCloudWriter writer = {&ctx, upload_zip, upload_meta, upload_transfer, verify_upload, discard_upload, upload_fetch, upload_owns};
    VcsUploadLock lock;
    const VcsLockOps ops={inspect_owner,create_guard,remove_guard};
    if (!vcs_acquire_upload(&lock,&writer,&ctx.claim,&ops,title_id,err_buf,err_cap)) return 0;
    int result = VCS_PUBLISH_FAILED, cleanup_ok = 1;
    VcsRemoteInfo check;
    if (vcs_webdav_fetch_status(cfg, title_id, &check, NULL, 0, NULL, err_buf, err_cap)) {
        if (!vcs_same_version(&check,expected)) {
            snprintf(err_buf, err_cap, "云端版本已变化，请刷新并确认后再上传");
        } else {
            result = vcs_publish(&writer, title_id, snapshot, meta_json, (size_t)mlen, &check);
            vcs_log("[dav] publish result=%d last_transfer=%d",result,ctx.transfer_status);
        }
    }
    if (result == VCS_PUBLISHED &&
        vcs_webdav_fetch_status(cfg, title_id, &check, NULL, 0, NULL, err_buf, err_cap) &&
        check.exists && !strcmp(check.sha256, sha256_hex) &&
        !strcmp(strrchr(check.latest_path, '/') + 1, snapshot)) {
        /* Rotate cloud history snapshots beyond cfg->max_history */
        if (progress_cb)
            progress_cb(0.96f, 0.0, "正在清理过期快照...", userdata);
        VcsHistoryItem hist[VCS_MAX_HISTORY_ITEMS];
        /* Drain complete batches, stop on stale listings or a failed deletion. */
        for (int pass=0; pass<16; ++pass) {
            int n = dav_list_history(cfg, title_id, hist, VCS_MAX_HISTORY_ITEMS);
            if (!vcs_history_confirmed(hist,n,snapshot)) { cleanup_ok=0; break; }
            if (n<=cfg->max_history) break;
            if (pass==15) { cleanup_ok=0; break; }
            int removed=0;
            for (int i=cfg->max_history; i<n; ++i) {
                if (!vcs_can_prune(hist,n,cfg->max_history,i,snapshot) ||
                    !strcmp(hist[i].rel_path,check.latest_path)) continue;
                if (!dav_delete(cfg, hist[i].rel_path)) cleanup_ok = 0;
                else ++removed;
                if (!cleanup_ok) break;
            }
            /* Unknown dates and tied timestamps are intentionally retained. */
            if (!cleanup_ok || !removed) break;
        }
    } else cleanup_ok = 0;
    int released = vcs_release_upload(&lock,&writer,&ops);
    if (!released) {
        snprintf(err_buf, err_cap, "请核对云端版本，写入锁 vcs-publish.lock 未确认解除");
        return result == VCS_PUBLISHED || result == VCS_MIRROR_FAILED ? 2 : 0;
    }
    if (result==VCS_LOST_CLAIM || result==VCS_VERSION_CHANGED || result==VCS_PUT_UNCONFIRMED) {
        snprintf(err_buf,err_cap,"%s",result==VCS_VERSION_CHANGED ? "云端版本已变化，请刷新核对" :
                 result==VCS_LOST_CLAIM ? "写入锁核对失败，请检查其他设备" :
                 "元数据 PUT 未确认，快照已保留，请核对历史");
        return 0;
    }
    if (result==VCS_INVALID_META) {
        snprintf(err_buf,err_cap,"本次元数据校验失败，未提交");
        return 0;
    }
    if (result==VCS_MOVE_FAILED || result==VCS_COMMIT_UNCONFIRMED) {
        const char *stage=result==VCS_MOVE_FAILED ? "快照" : "元数据";
        if (ctx.transfer_status)
            snprintf(err_buf,err_cap,"%s未确认（MOVE HTTP %d），请刷新核对云端",stage,ctx.transfer_status);
        else
            snprintf(err_buf,err_cap,"%s未确认（MOVE 响应不完整），请刷新核对云端",stage);
        return 0;
    }
    if (result == VCS_PUBLISH_FAILED) return 0;
    if (result == VCS_MIRROR_FAILED || !cleanup_ok) {
        snprintf(err_buf, err_cap, "%s", result == VCS_MIRROR_FAILED ?
                 "快照已提交，旧版 latest.zip 同步失败" : "已提交，请刷新核对云端版本及历史保留情况");
        return 2;
    }
    if (progress_cb) progress_cb(1.0f, 0.0, "上传完成！", userdata);
    return 1;
}

typedef struct { FILE *fp; size_t bytes; } DownloadSink;

static size_t download_write(char *ptr, size_t size, size_t count, void *ud) {
    DownloadSink *sink = (DownloadSink *)ud;
    if (!size || count > (VCS_MAX_BYTES - sink->bytes) / size) return 0;
    size_t n = fwrite(ptr, 1, size * count, sink->fp);
    sink->bytes += n;
    return n;
}

int vcs_webdav_download_file(const VcsConfig *cfg,
                             const char *remote_rel_path,
                             const char *local_dest_path,
                             const char *expected_sha256,
                             VcsProgressFn progress_cb,
                             void *userdata,
                             char *err_buf,
                             size_t err_cap) {
    FILE *f = fopen(local_dest_path, "wb");
    if (!f) {
        snprintf(err_buf, err_cap, "无法创建本地临时下载文件");
        return 0;
    }

    char url[512];
    build_dav_url(cfg, remote_rel_path, url, sizeof(url));

    CURL *c = make_curl_base(cfg, url);
    if (!c) {
        fclose(f);
        snprintf(err_buf, err_cap, "初始化 CURL 失败");
        return 0;
    }

    CurlProgCtx pctx = {0};
    pctx.cb = progress_cb;
    pctx.ud = userdata;
    pctx.stage = "正在从云端下载存档...";
    pctx.is_upload = 0;
    SceRtcTick t0;
    sceRtcGetCurrentTick(&t0);
    pctx.start_tick = t0.tick;

    DownloadSink sink = {f, 0};
    curl_easy_setopt(c, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)VCS_MAX_BYTES);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, download_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    if (progress_cb) {
        curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, curl_xfer_cb);
        curl_easy_setopt(c, CURLOPT_XFERINFODATA, &pctx);
    }

    CURLcode rc = dav_perform(c, "GET download");
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);
    if (fclose(f) != 0) rc = CURLE_WRITE_ERROR;
    if (rc != CURLE_OK || code != 200) sceIoRemove(local_dest_path);

    if (rc != CURLE_OK) {
        snprintf(err_buf, err_cap, "下载失败: %s", (rc==CURLE_COULDNT_RESOLVE_HOST ? "域名解析失败" : rc==CURLE_COULDNT_CONNECT ? "服务器无法连接" : curl_easy_strerror(rc)));
        return 0;
    }
    if (code != 200) {
        snprintf(err_buf, err_cap, "云端文件不存在或下载失败 (HTTP %ld)", code);
        return 0;
    }

    char snapshot_sha[65];
    if (!expected_sha256) expected_sha256 = vcs_snapshot_digest(remote_rel_path, snapshot_sha);
    if (expected_sha256 && expected_sha256[0]) {
        if (progress_cb)
            progress_cb(0.95f, 0.0, "正在校验 SHA-256 完整性...", userdata);
        char actual[65] = {0};
        if (!vcs_sha256_file(local_dest_path, actual) || strcmp(actual, expected_sha256) != 0) {
            sceIoRemove(local_dest_path);
            snprintf(err_buf, err_cap, "下载校验失败（SHA-256 不一致），已中止覆盖");
            return 0;
        }
    }
    return 1;
}
