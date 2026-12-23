#include "../modules/server.h"
#include "../modules/readback.h"
#include <psp2/net/netctl.h>
#include "tls_webdav.h"
#include "native_shared.h"
#include "../modules/settings_io.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>
#include <psa/crypto_extra.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/net/net.h>
#include <psp2/rtc.h>
#include "../modules/upload_lock.h"

#include <stdlib.h>
#include <string.h>
#include "../modules/cloud_save.h"

extern void ui_log(const char *fmt, ...);
extern void vcs_sample_memory(const char *stage);

static void base64_encode(const uint8_t *in, size_t len, char *out, size_t cap) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t oi = 0;
    for (size_t i = 0; i < len && oi + 4 < cap; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < len) v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < len) v |= ((uint32_t)in[i + 2]);
        out[oi++] = tbl[(v >> 18) & 0x3F];
        out[oi++] = tbl[(v >> 12) & 0x3F];
        out[oi++] = (i + 1 < len) ? tbl[(v >> 6) & 0x3F] : '=';
        out[oi++] = (i + 2 < len) ? tbl[v & 0x3F] : '=';
    }
    out[oi] = '\0';
}

int vcs_dav_load_config(VcsDavConfig *cfg) {
    return vcs_load_settings(cfg)==1 && vcs_server_url(cfg->webdav_url) &&
           cfg->username[0] && cfg->password[0];
}

int vcs_sha256_file(const char *path, char out_hex[65]) {
    out_hex[0] = '\0';
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0)
        return 0;

    uint8_t *buf = (uint8_t *)malloc(16384);
    if (!buf) {
        sceIoClose(fd);
        return 0;
    }

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);

    int r;
    while ((r = sceIoRead(fd, buf, 16384)) > 0) {
        mbedtls_sha256_update(&ctx, buf, (size_t)r);
    }
    sceIoClose(fd);
    free(buf);

    if (r < 0) {
        mbedtls_sha256_free(&ctx);
        return 0;
    }

    uint8_t digest[32];
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);

    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2]     = hex[(digest[i] >> 4) & 0xF];
        out_hex[i * 2 + 1] = hex[digest[i] & 0xF];
    }
    out_hex[64] = '\0';
    return 1;
}

/* ==================== URL & Transport ==================== */

typedef struct {
    int      is_https;
    char     host[128];
    uint16_t port;
    char     path[384];
} ParsedUrl;

static int parse_url(const char *url, ParsedUrl *u) {
    memset(u, 0, sizeof(*u));
    const char *p = url;
    if (strncmp(p, "https://", 8) == 0) {
        u->is_https = 1;
        u->port = 443;
        p += 8;
    } else {
        return 0;
    }

    const char *slash = strchr(p, '/');
    const char *host_end = slash ? slash : (p + strlen(p));
    const char *colon = strchr(p, ':');
    if (colon && colon < host_end) {
        size_t hlen = (size_t)(colon - p);
        if (hlen == 0 || hlen >= sizeof(u->host)) return 0;
        memcpy(u->host, p, hlen);
        u->host[hlen] = '\0';
        const char *ps = colon + 1;
        if (ps >= host_end) return 0;
        unsigned long pv = 0;
        for (const char *q = ps; q < host_end; q++) {
            if (*q < '0' || *q > '9') return 0;
            pv = pv * 10UL + (unsigned long)(*q - '0');
            if (pv > 65535UL) return 0;
        }
        if (pv == 0) return 0;
        u->port = (uint16_t)pv;
    } else {
        size_t hlen = (size_t)(host_end - p);
        if (hlen == 0 || hlen >= sizeof(u->host)) return 0;
        memcpy(u->host, p, hlen);
        u->host[hlen] = '\0';
    }

    if (slash) {
        if (strlen(slash) >= sizeof(u->path)) return 0;
        sceClibSnprintf(u->path, sizeof(u->path), "%s", slash);
    } else {
        sceClibSnprintf(u->path, sizeof(u->path), "/");
    }
    return 1;
}

typedef struct {
    int           sock;
    volatile int *cancel;
} NetBioCtx;

static int bio_send(void *ctx, const unsigned char *buf, size_t len) {
    NetBioCtx *nc = (NetBioCtx *)ctx;
    if (nc->cancel && *nc->cancel)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    int r = sceNetSend(nc->sock, buf, (unsigned int)len, 0);
    if (r < 0)
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return r;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len) {
    NetBioCtx *nc = (NetBioCtx *)ctx;
    if (nc->cancel && *nc->cancel)
        return MBEDTLS_ERR_SSL_WANT_READ;
    int r = sceNetRecv(nc->sock, buf, (unsigned int)len, 0);
    if (r == 0)
        return 0;
    if (r < 0)
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return r;
}

typedef struct {
    int                      use_tls;
    NetBioCtx                bio;
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_x509_crt         cacert;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context  entropy;
    int                      tls_inited;
} TlsConn;

static int g_psa_inited = 0;

/* The single TLS owner keeps its PSA global state for the process lifetime.
 * Abort only the live handle belonging to the cancelling operation. */
extern void ui_lock(void);
extern void ui_unlock(void);
static volatile int *net_owner;
static int active_rid = -1, active_sock = -1;
static int track_net(volatile int *flag, int rid, int sock) {
    ui_lock();
    net_owner = flag;
    active_rid = rid;
    active_sock = sock;
    int cancelled = flag && *flag;
    ui_unlock();
    return cancelled;
}
void vcs_dav_cancel(volatile int *flag) {
    ui_lock();
    if (flag && net_owner == flag) {
        if (active_rid >= 0) sceNetResolverAbort(active_rid, 0);
        if (active_sock >= 0) sceNetSocketAbort(active_sock, 0);
    }
    ui_unlock();
}

/* Load PEM certificates from cacert.pem one certificate block at a time (keeps peak RAM minimal) */
static int load_cacert_streaming(mbedtls_x509_crt *chain, const char *path) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0)
        return 0;

    char *io_buf   = (char *)malloc(8192);
    char *cert_buf = (char *)malloc(8192);
    if (!io_buf || !cert_buf) {
        free(io_buf);
        free(cert_buf);
        sceIoClose(fd);
        return 0;
    }

    int loaded = 0;
    int in_cert = 0;
    size_t clen = 0;
    char line[256];
    size_t llen = 0;

    int r;
    while ((r = sceIoRead(fd, io_buf, 8192)) > 0) {
        for (int i = 0; i < r; i++) {
            char c = io_buf[i];
            if (llen + 2 < sizeof(line))
                line[llen++] = c;
            if (c == '\n') {
                line[llen] = '\0';
                if (!in_cert) {
                    if (strstr(line, "-----BEGIN CERTIFICATE-----")) {
                        in_cert = 1;
                        clen = 0;
                        memcpy(cert_buf, line, llen);
                        clen = llen;
                    }
                } else {
                    if (clen + llen + 1 < 8192) {
                        memcpy(cert_buf + clen, line, llen);
                        clen += llen;
                    }
                    if (strstr(line, "-----END CERTIFICATE-----")) {
                        cert_buf[clen] = '\0';
                        if (mbedtls_x509_crt_parse(chain, (const unsigned char *)cert_buf, clen + 1) == 0)
                            loaded++;
                        in_cert = 0;
                        clen = 0;
                    }
                }
                llen = 0;
            }
        }
    }

    sceIoClose(fd);
    free(io_buf);
    free(cert_buf);
    return loaded;
}

static int tls_conn_open(TlsConn *c, const ParsedUrl *u, int verify_ssl, volatile int *cancel_flag,
                         char *err_buf, size_t err_cap) {
    memset(c, 0, sizeof(*c));
    c->bio.sock   = -1;
    c->bio.cancel = cancel_flag;
    c->use_tls    = u->is_https;

    int state;
    if (sceNetCtlInetGetState(&state)==0 && state==SCE_NETCTL_STATE_DISCONNECTED) {
        snprintf(err_buf,err_cap,"网络不可用，请检查 Wi-Fi 连接");
        return 0;
    }
    /* 1. DNS resolve */
    SceNetInAddr addr;
    memset(&addr, 0, sizeof(addr));
    int rid = sceNetResolverCreate("vcs_dns", NULL, 0);
    if (rid < 0) {
        sceClibSnprintf(err_buf, err_cap, "DNS 初始化失败 (0x%08X)", (unsigned)rid);
        return 0;
    }
    int rrc = track_net(cancel_flag, rid, -1) ? -1 :
        sceNetResolverStartNtoa(rid, u->host, &addr, 5 * 1000000, 1, 0);
    track_net(NULL, -1, -1);
    sceNetResolverDestroy(rid);
    if (rrc < 0 || (cancel_flag && *cancel_flag)) {
        sceClibSnprintf(err_buf, err_cap, "域名解析失败: %s", u->host);
        return 0;
    }

    /* 2. TCP connect with timeouts */
    int sock = sceNetSocket("vcs_dav", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM, 0);
    if (sock < 0) {
        sceClibSnprintf(err_buf, err_cap, "创建 Socket 失败 (0x%08X)", (unsigned)sock);
        return 0;
    }
    int timeout_us = 25 * 1000000;
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVTIMEO, &timeout_us, sizeof(timeout_us));
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_SNDTIMEO, &timeout_us, sizeof(timeout_us));

    SceNetSockaddrIn sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_len    = sizeof(sin);
    sin.sin_family = SCE_NET_AF_INET;
    sin.sin_port   = sceNetHtons(u->port);
    sin.sin_addr   = addr;

    c->bio.sock = sock;
    int crc = track_net(cancel_flag, -1, sock) ? -1 :
        sceNetConnect(sock, (SceNetSockaddr *)&sin, sizeof(sin));
    if (crc < 0 || (cancel_flag && *cancel_flag)) {
        sceClibSnprintf(err_buf, err_cap, "连接服务器失败 (%s:%u)", u->host, (unsigned)u->port);
        return 0;
    }
    if (!u->is_https)
        return 1;

    /* 3. mbedTLS handshake */
    if (!g_psa_inited) {
        if (psa_crypto_init() != PSA_SUCCESS) {
            sceClibSnprintf(err_buf, err_cap, "PSA 加密子系统初始化失败");
            return 0;
        }
        g_psa_inited = 1;
    }

    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_x509_crt_init(&c->cacert);
    mbedtls_ctr_drbg_init(&c->drbg);
    mbedtls_entropy_init(&c->entropy);
    c->tls_inited = 1;

    static const unsigned char pers[] = "vitacloudsave_tls";
    int rc = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy, pers, sizeof(pers) - 1);
    if (rc != 0) {
        sceClibSnprintf(err_buf, err_cap, "TLS 随机数初始化失败 (-0x%04X)", (unsigned)(-rc));
        return 0;
    }

    rc = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        sceClibSnprintf(err_buf, err_cap, "TLS 配置失败 (-0x%04X)", (unsigned)(-rc));
        return 0;
    }

    if (verify_ssl) {
        int certs_loaded = load_cacert_streaming(&c->cacert, VCS_CACERT_PATH);
        if (certs_loaded <= 0) {
            /* Never silently downgrade to VERIFY_NONE when verify_ssl=1 */
            sceClibSnprintf(err_buf, err_cap, "缺少或无法加载 CA 证书 cacert.pem，已中止连接");
            return 0;
        }
        vcs_sample_memory("CA");
        mbedtls_ssl_conf_ca_chain(&c->conf, &c->cacert, NULL);
        mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    } else {
        mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);
    }
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);

    rc = mbedtls_ssl_setup(&c->ssl, &c->conf);
    if (rc != 0) {
        sceClibSnprintf(err_buf, err_cap, "TLS Setup 失败 (-0x%04X)", (unsigned)(-rc));
        return 0;
    }
    if (mbedtls_ssl_set_hostname(&c->ssl, u->host) != 0) {
        snprintf(err_buf, err_cap, "无法设置 TLS 主机名");
        return 0;
    }
    mbedtls_ssl_set_bio(&c->ssl, &c->bio, bio_send, bio_recv, NULL);

    while ((rc = mbedtls_ssl_handshake(&c->ssl)) != 0) {
        if (cancel_flag && *cancel_flag) {
            sceClibSnprintf(err_buf, err_cap, "已取消操作");
            return 0;
        }
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            sceClibSnprintf(err_buf, err_cap, "TLS 握手失败 (-0x%04X)", (unsigned)(-rc));
            return 0;
        }
    }
    vcs_sample_memory("TLS");
    return 1;
}

static void tls_conn_close(TlsConn *c) {
    if (c->tls_inited) {
        if (!c->bio.cancel || !*c->bio.cancel) mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_x509_crt_free(&c->cacert);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->conf);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
        c->tls_inited = 0;
    }
    if (c->bio.sock >= 0) {
        track_net(NULL, -1, -1);
        sceNetSocketClose(c->bio.sock);
        c->bio.sock = -1;
    }
}

static int tls_write_all(TlsConn *c, const uint8_t *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        if (c->bio.cancel && *c->bio.cancel)
            return -1;
        int r = c->use_tls
                ? mbedtls_ssl_write(&c->ssl, data + sent, len - sent)
                : sceNetSend(c->bio.sock, data + sent, (unsigned int)(len - sent), 0);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (r <= 0)
            return -1;
        sent += (size_t)r;
    }
    return 0;
}

static int tls_read_some(TlsConn *c, uint8_t *buf, size_t cap) {
    for (;;) {
        if (c->bio.cancel && *c->bio.cancel)
            return -2;
        int r = c->use_tls
                ? mbedtls_ssl_read(&c->ssl, buf, cap)
                : sceNetRecv(c->bio.sock, buf, (unsigned int)cap, 0);
        if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
            continue;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
            return 0;
        return r;
    }
}

/* ==================== HTTP/1.1 Request Engine ==================== */

static int strncasecmp_local(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb || ca == 0) return (int)ca - (int)cb;
    }
    return 0;
}

static const char *strcasestr_local(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (!nlen) return hay;
    for (; *hay; hay++) {
        if (strncasecmp_local(hay, needle, nlen) == 0)
            return hay;
    }
    return NULL;
}

typedef struct {
    int      http_status;
    char     etag[128], modified[30];
    int      chunked;
    int64_t  content_length;
    VcsReadback *verify;
    char    *mem_body;
    size_t   mem_len;
    size_t   mem_cap;
    SceUID   out_fd;
    uint64_t rx_bytes;
    VcsDavProgressFn prog_cb;
    void    *prog_ud;
    const char *prog_stage;
} HttpRespSink;

static int sink_write(HttpRespSink *s, const uint8_t *data, size_t len) {
    if (len == 0)
        return 1;
    if (len > VCS_MAX_BYTES - s->rx_bytes) return 0;
    s->rx_bytes += len;
    if (s->verify) return vcs_verify_feed(s->verify,data,len);
    if (s->out_fd >= 0) {
        if (sceIoWrite(s->out_fd, data, (SceSize)len) != (int)len)
            return 0;
    } else {
        if (s->mem_len + len + 1 > s->mem_cap) {
            size_t nc = s->mem_cap ? s->mem_cap * 2 : 4096;
            while (nc < s->mem_len + len + 1) nc *= 2;
            if (nc > 256 * 1024) return 0; /* cap in-memory XML/JSON to 256 KB */
            char *nb = (char *)realloc(s->mem_body, nc);
            if (!nb) return 0;
            s->mem_body = nb;
            s->mem_cap  = nc;
        }
        memcpy(s->mem_body + s->mem_len, data, len);
        s->mem_len += len;
        s->mem_body[s->mem_len] = '\0';
    }
    if (s->prog_cb && s->content_length > 0) {
        float f = (float)((double)s->rx_bytes / (double)s->content_length);
        if (f > 1.0f) f = 1.0f;
        s->prog_cb(f, s->prog_stage, s->prog_ud);
    }
    return 1;
}

#include "chunk.h"

static int http_request_impl(const VcsDavConfig *cfg,
                           const char *method,
                           const char *full_url,
                           const char *extra_headers,
                           const void *req_body,
                           size_t req_body_len,
                           const char *req_file_path,
                           uint64_t req_file_size,
                           HttpRespSink *sink,
                           VcsDavProgressFn up_prog_cb,
                           void *up_prog_ud,
                           const char *up_stage,
                           volatile int *cancel_flag,
                           char *err_buf,
                           size_t err_cap) {
    ParsedUrl u;
    if (strchr(full_url, '\r') || strchr(full_url, '\n') || !parse_url(full_url, &u)) {
        sceClibSnprintf(err_buf, err_cap, "无效的 WebDAV 地址");
        return 0;
    }

    unsigned redirects = 0;
retry:
    if (cancel_flag && *cancel_flag) {
        snprintf(err_buf, err_cap, "已取消操作");
        return 0;
    }
    TlsConn conn;
    if (!tls_conn_open(&conn, &u, cfg->verify_ssl, cancel_flag, err_buf, err_cap)) {
        tls_conn_close(&conn);
        return 0;
    }

    char up[260], b64[360];
    int ulen = sceClibSnprintf(up, sizeof(up), "%s:%s", cfg->username, cfg->password);
    base64_encode((const uint8_t *)up, (size_t)ulen, b64, sizeof(b64));

    uint64_t clen = req_file_path ? req_file_size : (uint64_t)req_body_len;
    char *hdr = (char *)malloc(2048);
    if (!hdr) {
        tls_conn_close(&conn);
        sceClibSnprintf(err_buf, err_cap, "内存不足");
        return 0;
    }

    char host_hdr[160];
    if ((u.is_https && u.port != 443) || (!u.is_https && u.port != 80))
        sceClibSnprintf(host_hdr, sizeof(host_hdr), "%s:%u", u.host, (unsigned)u.port);
    else
        sceClibSnprintf(host_hdr, sizeof(host_hdr), "%s", u.host);

    int hlen = sceClibSnprintf(hdr, 2048,
        "%s %s HTTP/1.1\r\n"
        "Host: %s\r\n"
        "User-Agent: VitaCloudSave/2.1.6 (PSVita)\r\n"
        "Authorization: Basic %s\r\n"
        "Connection: close\r\n"
        "Content-Length: %llu\r\n"
        "%s\r\n",
        method, u.path, host_hdr, b64,
        (unsigned long long)clen,
        extra_headers ? extra_headers : "");

    if (hlen <= 0 || hlen >= 2048 ||
        tls_write_all(&conn, (const uint8_t *)hdr, (size_t)hlen) < 0) {
        free(hdr);
        tls_conn_close(&conn);
        sceClibSnprintf(err_buf, err_cap, (cancel_flag && *cancel_flag) ? "已取消操作" : "发送请求头失败");
        return 0;
    }
    free(hdr);

    /* Send request body (memory or streaming file) */
    if (req_file_path && req_file_size > 0) {
        SceUID fd = sceIoOpen(req_file_path, SCE_O_RDONLY, 0);
        if (fd < 0) {
            tls_conn_close(&conn);
            sceClibSnprintf(err_buf, err_cap, "无法读取待上传文件");
            return 0;
        }
        uint8_t *io = (uint8_t *)malloc(16384);
        if (!io) {
            sceIoClose(fd);
            tls_conn_close(&conn);
            sceClibSnprintf(err_buf, err_cap, "内存不足");
            return 0;
        }
        uint64_t sent = 0;
        int ok = 1;
        while (sent < req_file_size) {
            if (cancel_flag && *cancel_flag) { ok = 0; break; }
            uint64_t remaining = req_file_size - sent;
            int r = sceIoRead(fd, io, remaining > 16384 ? 16384 : (SceSize)remaining);
            if (r <= 0) { ok = 0; break; }
            if (tls_write_all(&conn, io, (size_t)r) < 0) { ok = 0; break; }
            sent += (uint64_t)r;
            if (up_prog_cb) {
                float f = (float)((double)sent / (double)req_file_size);
                if (f > 1.0f) f = 1.0f;
                up_prog_cb(f, up_stage, up_prog_ud);
            }
        }
        free(io);
        sceIoClose(fd);
        if (!ok) {
            tls_conn_close(&conn);
            sceClibSnprintf(err_buf, err_cap, (cancel_flag && *cancel_flag) ? "已取消操作" : "上传数据中断");
            return 0;
        }
    } else if (req_body && req_body_len > 0) {
        if (tls_write_all(&conn, (const uint8_t *)req_body, req_body_len) < 0) {
            tls_conn_close(&conn);
            sceClibSnprintf(err_buf, err_cap, "发送请求体失败");
            return 0;
        }
    }

    /* Read response headers + body */
    uint8_t *rx = (uint8_t *)malloc(16384);
    char    *rhdr = (char *)malloc(8192);
    if (!rx || !rhdr) {
        free(rx);
        free(rhdr);
        tls_conn_close(&conn);
        sceClibSnprintf(err_buf, err_cap, "内存不足");
        return 0;
    }

    size_t rh_len = 0;
    int hdr_done = 0;
    int redirected = 0;
    sink->http_status    = 0;
    sink->chunked        = 0;
    sink->content_length = -1;
    ChunkDec cdec;
    memset(&cdec, 0, sizeof(cdec));

    int ok = 1;
    for (;;) {
        int r = tls_read_some(&conn, rx, 16384);
        if (r == 0)
            break;
        if (r < 0) {
            ok = 0;
            sceClibSnprintf(err_buf, err_cap, (r == -2) ? "已取消操作" : "读取响应中断");
            break;
        }
        const uint8_t *body_ptr = rx;
        size_t body_len = (size_t)r;

        if (!hdr_done) {
            size_t avail = 8191 - rh_len;
            size_t copy  = (body_len < avail) ? body_len : avail;
            memcpy(rhdr + rh_len, rx, copy);
            rh_len += copy;
            rhdr[rh_len] = '\0';

            char *sep = strstr(rhdr, "\r\n\r\n");
            if (!sep) {
                if (rh_len >= 8191) {
                    ok = 0;
                    sceClibSnprintf(err_buf, err_cap, "HTTP 响应头过长");
                    break;
                }
                continue;
            }
            hdr_done = 1;
            *sep = '\0';

            /* Parse status code */
            char *sp = strchr(rhdr, ' ');
            if (sp) sink->http_status = (int)strtoull(sp + 1, NULL, 10);

            /* Redirect bodies never reach the download sink. Only replay the
             * original method within the configured scheme, host and port. */
            int status = sink->http_status;
            if (status==200 && !strcmp(method,"GET")) {
                const char *p=rhdr;
                while (*p) {
                    const char *next=strstr(p,"\r\n");
                    size_t length=next ? (size_t)(next-p) : strlen(p);
                    vcs_meta_header(sink->etag,p,length);
                    vcs_date_header(sink->modified,p,length);
                    if (!next) break;
                    p=next+2;
                }
            }
            if (status == 301 || status == 302 || status == 307 || status == 308) {
                const char *loc = strcasestr_local(rhdr, "\r\nLocation:");
                if (loc && redirects < 3) {
                    loc += 11;
                    while (*loc == ' ' || *loc == '\t') ++loc;
                    const char *end = strchr(loc, '\r');
                    size_t n = end ? (size_t)(end - loc) : strlen(loc);
                    char target[512];
                    if (n && n < sizeof(target)) {
                        memcpy(target, loc, n);
                        target[n] = 0;
                        if (target[0] == '/' && target[1] != '/' && n < sizeof(u.path)) {
                            memcpy(u.path, target, n + 1);
                            redirected = 1;
                        } else {
                            ParsedUrl next;
                            if (parse_url(target, &next) && next.is_https == u.is_https &&
                                next.port == u.port && !strncasecmp_local(next.host, u.host, sizeof(u.host))) {
                                u = next;
                                redirected = 1;
                            }
                        }
                        if (strchr(target, '\n') || strchr(target, ' ') || strchr(target, '#'))
                            redirected = 0;
                    }
                }
                if (!redirected) {
                    ok = 0;
                    snprintf(err_buf, err_cap, "重定向跨站、地址无效或次数过多");
                }
                break;
            }
            const char *te = strcasestr_local(rhdr, "\r\nTransfer-Encoding:");
            const char *cl = strcasestr_local(rhdr, "\r\nContent-Length:");
            if (te) {
                te += 20;
                while (*te == ' ' || *te == '\t') te++;
                if (cl || strncasecmp_local(te, "chunked", 7) || (te[7] && te[7] != '\r')) {
                    ok = 0;
                    snprintf(err_buf, err_cap, "不支持的 HTTP 传输编码");
                    break;
                }
                sink->chunked = 1;
            }
            if (cl) {
                cl += 17;
                while (*cl == ' ' || *cl == '\t') cl++;
                uint64_t clv = 0;
                const char *first = cl;
                while (*cl >= '0' && *cl <= '9') {
                    clv = clv * 10ULL + (uint64_t)(*cl++ - '0');
                    if (clv > VCS_MAX_BYTES) break;
                }
                int bad = cl == first || clv > VCS_MAX_BYTES;
                while (*cl == ' ' || *cl == '\t') cl++;
                if (bad || (*cl && *cl != '\r') || strcasestr_local(cl, "\r\nContent-Length:")) {
                    ok = 0;
                    snprintf(err_buf, err_cap, "HTTP 文件大小无效或超过 128 MiB");
                    break;
                }
                sink->content_length = (int64_t)clv;
            }

            size_t consumed_hdr = (size_t)((sep + 4) - rhdr);
            size_t leftover_in_rhdr = rh_len - consumed_hdr;
            if (leftover_in_rhdr > 0) {
                const uint8_t *lp = (const uint8_t *)(sep + 4);
                if (sink->chunked) {
                    if (!chunk_feed(&cdec, sink, lp, leftover_in_rhdr)) { ok = 0; break; }
                } else {
                    size_t take = leftover_in_rhdr;
                    if (sink->content_length >= 0) {
                        uint64_t rem = ((uint64_t)sink->content_length > sink->rx_bytes)
                                     ? ((uint64_t)sink->content_length - sink->rx_bytes) : 0;
                        if ((uint64_t)take > rem) take = (size_t)rem;
                    }
                    if (take > 0 && !sink_write(sink, lp, take)) { ok = 0; break; }
                }
            }
            if (copy < body_len) {
                body_ptr = rx + copy;
                body_len = body_len - copy;
            } else {
                body_len = 0;
            }
        }

        if (hdr_done && body_len > 0) {
            if (sink->chunked) {
                if (!chunk_feed(&cdec, sink, body_ptr, body_len)) { ok = 0; break; }
                if (cdec.state == 3) break;
            } else {
                size_t take = body_len;
                if (sink->content_length >= 0) {
                    uint64_t rem = ((uint64_t)sink->content_length > sink->rx_bytes)
                                 ? ((uint64_t)sink->content_length - sink->rx_bytes) : 0;
                    if ((uint64_t)take > rem) take = (size_t)rem;
                }
                if (take > 0 && !sink_write(sink, body_ptr, take)) { ok = 0; break; }
                if (sink->content_length >= 0 && (int64_t)sink->rx_bytes >= sink->content_length)
                    break;
            }
        }
        if (hdr_done && (sink->http_status == 204 || cdec.state == 3 ||
                         (sink->content_length >= 0 && sink->rx_bytes == (uint64_t)sink->content_length)))
            break;
    }

    free(rx);
    free(rhdr);
    tls_conn_close(&conn);

    if (redirected) {
        ui_log("[dav] %s redirect http=%d",method,sink->http_status);
        ++redirects;
        goto retry;
    }
    if (ok && !hdr_done) {
        sceClibSnprintf(err_buf, err_cap, "服务器未返回有效响应");
        return 0;
    }
    if (ok && sink->http_status != 204 && sink->http_status != 304) {
        if (sink->chunked && cdec.state != 3) {
            sceClibSnprintf(err_buf, err_cap, "HTTP 分块响应未完整结束");
            return 0;
        }
        if (!sink->chunked && sink->content_length >= 0 &&
            sink->rx_bytes != (uint64_t)sink->content_length) {
            sceClibSnprintf(err_buf, err_cap, "HTTP 响应不完整（收到 %llu / %lld 字节）",
                            (unsigned long long)sink->rx_bytes, (long long)sink->content_length);
            return 0;
        }
    }
    return ok;
}

/* ==================== WebDAV High-Level Operations ==================== */

static int http_do_request(const VcsDavConfig *cfg,
                           const char *method,
                           const char *full_url,
                           const char *extra_headers,
                           const void *req_body,
                           size_t req_body_len,
                           const char *req_file_path,
                           uint64_t req_file_size,
                           HttpRespSink *sink,
                           VcsDavProgressFn up_prog_cb,
                           void *up_prog_ud,
                           const char *up_stage,
                           volatile int *cancel_flag,
                           char *err_buf,
                           size_t err_cap) {
    int ok=http_request_impl(cfg,method,full_url,extra_headers,req_body,req_body_len,
                             req_file_path,req_file_size,sink,up_prog_cb,up_prog_ud,
                             up_stage,cancel_flag,err_buf,err_cap);
    const char *leaf=strrchr(full_url,'/');
    const char *stage=sink->verify ? "verify" :
        !leaf ? "request" : !strcmp(leaf,"/owner.json") ? "owner" : !strcmp(leaf,"/save.zip") ? "stage-zip" :
        !strcmp(leaf,"/meta.tmp") ? "stage-meta" :
        !strcmp(leaf,"/latest.meta.json") ? "latest-meta" :
        !strcmp(leaf,"/latest.zip") ? "mirror" :
        strstr(full_url,"/history/") ? "history" :
        strstr(full_url,"/vcs-publish.lock/") ? "lock" : "collection";
    ui_log("[dav] %s %s http=%d transport=%d cancel=%d",method,stage,
           sink->http_status,ok,cancel_flag && *cancel_flag);
    return ok;
}

static void build_url(const VcsDavConfig *cfg, const char *rel, char *out, size_t cap) {
    vcs_build_url(out, cap, cfg->webdav_url, cfg->remote_root, rel);
}

static int dav_mkcol(const VcsDavConfig *cfg, const char *rel_dir, volatile int *cancel_flag, int exclusive,
                     char *err_buf, size_t err_cap) {
    char url[512];
    if (rel_dir && rel_dir[0]) {
        char tmp[256];
        sceClibSnprintf(tmp, sizeof(tmp), "%s/", rel_dir);
        build_url(cfg, tmp, url, sizeof(url));
    } else {
        build_url(cfg, "", url, sizeof(url));
    }

    HttpRespSink s;
    memset(&s, 0, sizeof(s));
    s.out_fd = -1;
    int ok = http_do_request(cfg, "MKCOL", url, NULL, NULL, 0, NULL, 0,
                             &s, NULL, NULL, NULL, cancel_flag, err_buf, err_cap);
    free(s.mem_body);
    if (!ok) return 0;
    if (exclusive) {
        if (s.http_status==201) return 1;
        if (s.http_status==405 || s.http_status==200 || s.http_status==204)
            return exclusive==2 ? 1 : -1;
        return 0;
    }
    if (s.http_status == 200 || s.http_status == 201 || s.http_status == 204 || s.http_status == 405)
        return 1;
    if (s.http_status == 401 || s.http_status == 403)
        sceClibSnprintf(err_buf, err_cap, "认证失败 (HTTP %d)，请检查账号和应用密码", s.http_status);
    else
        sceClibSnprintf(err_buf, err_cap, "创建云端目录失败 (HTTP %d)", s.http_status);
    return 0;
}

static int dav_transfer(const char *method, const VcsDavConfig *cfg, const char *src_rel, const char *dst_rel, volatile int *cancel_flag) {
    char src_url[512], dst_url[512], extra[600], err[128];
    build_url(cfg, src_rel, src_url, sizeof(src_url));
    build_url(cfg, dst_rel, dst_url, sizeof(dst_url));
    if (!src_url[0] || !dst_url[0]) return 0;
    sceClibSnprintf(extra, sizeof(extra), "Destination: %s\r\nOverwrite: %s\r\n", dst_url, vcs_no_overwrite(dst_rel) ? "F" : "T");

    HttpRespSink s;
    memset(&s, 0, sizeof(s));
    s.out_fd = -1;
    int ok = http_do_request(cfg, method, src_url, extra, NULL, 0, NULL, 0,
                             &s, NULL, NULL, NULL, cancel_flag, err, sizeof(err));
    free(s.mem_body);
    return ok ? s.http_status : 0;
}

static int dav_delete(const VcsDavConfig *cfg, const char *rel, volatile int *cancel_flag) {
    char url[512], err[128];
    build_url(cfg, rel, url, sizeof(url));

    HttpRespSink s;
    memset(&s, 0, sizeof(s));
    s.out_fd = -1;
    int ok = http_do_request(cfg, "DELETE", url, NULL, NULL, 0, NULL, 0,
                             &s, NULL, NULL, NULL, cancel_flag, err, sizeof(err));
    free(s.mem_body);
    return (ok && (s.http_status == 200 || s.http_status == 204 || s.http_status == 404));
}

static int dav_list_history(const VcsDavConfig *cfg, const char *title_id,
                            VcsDavHistoryItem *items, int max_items, volatile int *cancel_flag) {
    char rel[128], url[512], err[128];
    sceClibSnprintf(rel, sizeof(rel), "%s/history/", title_id);
    build_url(cfg, rel, url, sizeof(url));

    static const char prop_xml[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\" ?>"
        "<D:propfind xmlns:D=\"DAV:\">"
        "<D:prop><D:getcontentlength/><D:getlastmodified/></D:prop>"
        "</D:propfind>";

    HttpRespSink s;
    memset(&s, 0, sizeof(s));
    s.out_fd = -1;
    int ok = http_do_request(cfg, "PROPFIND", url,
                             "Depth: 1\r\nContent-Type: application/xml; charset=utf-8\r\n",
                             prop_xml, sizeof(prop_xml) - 1, NULL, 0,
                             &s, NULL, NULL, NULL, cancel_flag, err, sizeof(err));
    if (!ok || s.http_status != 207 || !s.mem_body || strlen(s.mem_body)!=s.mem_len) {
        free(s.mem_body);
        return ok && s.http_status==404 ? 0 : -1;
    }

    int count = vcs_history_xml(s.mem_body,title_id,items,max_items);
    free(s.mem_body);
    return count;
}

int vcs_dav_fetch_status(const VcsDavConfig *cfg,
                         const char *title_id,
                         VcsDavRemoteInfo *out_info,
                         VcsDavHistoryItem *out_history,
                         int max_history,
                         int *out_history_count,
                         volatile int *cancel_flag,
                         char *err_buf,
                         size_t err_cap) {
    memset(out_info, 0, sizeof(*out_info));
    if (out_history_count) *out_history_count = -1;

    if (out_history && max_history > 0 && out_history_count && !(cancel_flag && *cancel_flag)) {
        *out_history_count = dav_list_history(cfg, title_id, out_history, max_history, cancel_flag);
    }

    char rel[128], url[512];
    sceClibSnprintf(rel, sizeof(rel), "%s/latest.meta.json", title_id);
    build_url(cfg, rel, url, sizeof(url));

    HttpRespSink s;
    memset(&s, 0, sizeof(s));
    s.out_fd = -1;
    int ok = http_do_request(cfg, "GET", url, NULL, NULL, 0, NULL, 0,
                             &s, NULL, NULL, NULL, cancel_flag, err_buf, err_cap);
    if (!ok) {
        free(s.mem_body);
        return 0;
    }
    if (s.http_status == 401 || s.http_status == 403) {
        free(s.mem_body);
        sceClibSnprintf(err_buf, err_cap, "WebDAV 鉴权失败 (HTTP %d)", s.http_status);
        return 0;
    }
    if (s.http_status != 200 && s.http_status != 404) {
        free(s.mem_body);
        sceClibSnprintf(err_buf, err_cap, "云端查询失败 (HTTP %d)", s.http_status);
        return 0;
    }
    if (s.http_status != 404 && (s.http_status != 200 || !s.mem_body)) {
        free(s.mem_body);
        snprintf(err_buf, err_cap, "云端元数据不可用 (HTTP %d)", (int)s.http_status);
        return 0;
    }
    if (s.http_status==200 && !vcs_parse_meta(s.mem_body,s.mem_len,title_id,out_info)) {
        free(s.mem_body);
        snprintf(err_buf,err_cap,"云端元数据损坏或游戏不匹配，请检查历史快照");
        return 0;
    }
    if (s.http_status==200) {
        memcpy(out_info->etag,s.etag,sizeof(out_info->etag));
        memcpy(out_info->modified,s.modified,sizeof(out_info->modified));
    }
    free(s.mem_body);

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
    const VcsDavConfig *cfg;
    const char *path;
    uint64_t size;
    VcsDavProgressFn progress;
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
    build_url(c->cfg,c->claim.path,url,sizeof(url));
    HttpRespSink s={0};
    s.out_fd=-1;
    char err[100]={0};
    int ok=http_do_request(c->cfg,"GET",url,NULL,NULL,0,NULL,0,&s,
                           NULL,NULL,NULL,NULL,err,sizeof(err));
    int state=vcs_owner_state(&c->claim,ok,s.http_status,s.mem_body,s.mem_len);
    free(s.mem_body);
    if (state!=VCS_OWNER_MINE) ui_log("[dav] owner state=%d",state);
    return state;
}

static int create_guard(void *ctx,const char *dir,int resume) {
    UploadCtx *c=ctx;
    return dav_mkcol(c->cfg,dir,c->cancel,resume ? 2 : 1,c->err,c->cap);
}
static int remove_guard(void *ctx,const char *dir) {
    UploadCtx *c=ctx;
    return dav_delete(c->cfg,dir,NULL);
}
static int upload_owns(void *ctx) { return inspect_owner(ctx)==VCS_OWNER_MINE; }

static int upload_put(UploadCtx *c, const char *rel, const char *json, size_t len, int mirror, const char *condition) {
    char url[512];
    build_url(c->cfg, rel, url, sizeof(url));
    HttpRespSink sink = {0};
    sink.out_fd = -1;
    char headers[208];
    int n=snprintf(headers,sizeof(headers),"Content-Type: application/%s\r\n%s%s",
                   json ? "json" : "zip",condition ? condition : "",condition ? "\r\n" : "");
    if (n<=0 || (size_t)n>=sizeof(headers)) return 0;
    int ok = http_do_request(c->cfg, "PUT", url, headers, json, len,
                             json ? NULL : c->path, json ? 0 : c->size, &sink,
                             (json || mirror) ? NULL : c->progress, c->ud, "正在上传云端快照...",
                             c->cancel, c->err, c->cap);
    free(sink.mem_body);
    if (!ok) return 0;
    if (sink.http_status == 200 || sink.http_status == 201 || sink.http_status == 204) return 1;
    snprintf(c->err, c->cap, "云端写入失败 (HTTP %d)", sink.http_status);
    return 0;
}

static int upload_zip(void *ctx, const char *rel, int mirror) {
    return upload_put(ctx, rel, NULL, 0, mirror, NULL);
}

static int upload_meta(void *ctx, const char *rel, const char *json, size_t len, const char *condition) {
    if (strstr(rel,"/latest.meta.json"))
        ui_log("[dav] metadata PUT guard=%s",!condition ? "owner+double-read" :
               !strncmp(condition,"If-Match:",9) ? "etag" :
               !strncmp(condition,"If-Unmodified-Since:",20) ? "date" : "create");
    return upload_put(ctx, rel, json, len, 0, condition);
}

static int verify_upload(void *ctx,const char *rel) {
    UploadCtx *c=ctx;
    if (c->progress) c->progress(0.85f,"正在回读云端快照并核对 SHA-256",c->ud);
    char url[512];
    build_url(c->cfg,rel,url,sizeof(url));
    VcsReadback v;
    HttpRespSink sink={0};
    sink.out_fd=-1; sink.verify=&v;
    int ok=vcs_verify_init(&v,c->size) && http_do_request(c->cfg,"GET",url,NULL,NULL,0,NULL,0,
                &sink,NULL,NULL,NULL,c->cancel,c->err,c->cap) && sink.http_status==200;
    ok=vcs_verify_finish(&v,rel,ok);
    if (!ok) snprintf(c->err,c->cap,"快照回读失败或已取消，未更新云端版本");
    return ok;
}
static int discard_upload(void *ctx,const char *rel) {
    UploadCtx *c=ctx;
    int ok=dav_delete(c->cfg,rel,NULL);
    if (!ok) snprintf(c->err,c->cap,"回读失败，未提交，历史中可能有未验证的快照");
    return ok;
}

static int upload_transfer(void *ctx, const char *method, const char *src, const char *dst) {
    UploadCtx *c = ctx;
    c->transfer_status=dav_transfer(method, c->cfg, src, dst, c->cancel);
    return c->transfer_status;
}

static int upload_fetch(void *ctx,const char *tid,VcsMetadata *info) {
    UploadCtx *c=ctx;
    return vcs_dav_fetch_status(c->cfg,tid,info,NULL,0,NULL,c->cancel, c->err,c->cap);
}

int vcs_dav_upload_save(const VcsDavConfig *cfg,
                        const char *title_id,
                        const char *title_name,
                        const char *local_zip_path,
                        const VcsDavRemoteInfo *expected,
                        uint64_t zip_size,
                        const char *sha256_hex,
                        int file_count,
                        VcsDavProgressFn progress_cb,
                        void *userdata,
                        volatile int *cancel_flag,
                        char *err_buf,
                        size_t err_cap) {
    if (progress_cb) progress_cb(0.20f, "正在准备云端目录...", userdata);

    char game_dir[64], hist_dir[80];
    sceClibSnprintf(game_dir, sizeof(game_dir), "%s", title_id);
    sceClibSnprintf(hist_dir, sizeof(hist_dir), "%s/history", title_id);

    if (!dav_mkcol(cfg, "", cancel_flag, 0, err_buf, err_cap))       return 0;
    if (!dav_mkcol(cfg, game_dir, cancel_flag, 0, err_buf, err_cap)) return 0;
    if (!dav_mkcol(cfg, hist_dir, cancel_flag, 0, err_buf, err_cap)) return 0;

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

    char esc_title[256], esc_dev[128], meta_json[1024];
    json_escape(title_name ? title_name : title_id, esc_title, sizeof(esc_title));
    json_escape(cfg->device_name, esc_dev, sizeof(esc_dev));

    int mlen = sceClibSnprintf(meta_json, sizeof(meta_json),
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
        title_id, esc_title, (unsigned long long)zip_size, file_count,
        sha256_hex, snapshot, (long long)now_t, esc_dev);

    if (mlen <= 0 || (size_t)mlen >= sizeof(meta_json)) {
        snprintf(err_buf, err_cap, "元数据过长");
        return 0;
    }
    UploadCtx ctx = {cfg, local_zip_path, zip_size, progress_cb, userdata,
                     cancel_flag, err_buf, err_cap, 0, {{0},{0}}};
    VcsCloudWriter writer = {&ctx, upload_zip, upload_meta, upload_transfer, verify_upload, discard_upload, upload_fetch, upload_owns};
    VcsUploadLock lock;
    const VcsLockOps ops={inspect_owner,create_guard,remove_guard};
    if (!vcs_acquire_upload(&lock,&writer,&ctx.claim,&ops,title_id,err_buf,err_cap)) return 0;
    int result = VCS_PUBLISH_FAILED, cleanup_ok = 1;
    VcsDavRemoteInfo check;
    if (vcs_dav_fetch_status(cfg, title_id, &check, NULL, 0, NULL, cancel_flag, err_buf, err_cap)) {
        if (!vcs_same_version(&check,expected)) {
            snprintf(err_buf, err_cap, "云端版本已变化，请刷新并确认后再上传");
        } else {
            result = vcs_publish(&writer, title_id, snapshot, meta_json, (size_t)mlen, &check);
            ui_log("[dav] publish result=%d last_transfer=%d",result,ctx.transfer_status);
        }
    }
    if (result == VCS_PUBLISHED &&
        vcs_dav_fetch_status(cfg, title_id, &check, NULL, 0, NULL, cancel_flag, err_buf, err_cap) &&
        check.exists && !strcmp(check.sha256, sha256_hex) &&
        !strcmp(strrchr(check.latest_path, '/') + 1, snapshot)) {
        /* Rotate cloud history snapshots beyond max_history */
        if (progress_cb) progress_cb(0.95f, "正在清理过期快照...", userdata);
        VcsDavHistoryItem hist[VCS_DAV_MAX_HISTORY];
        /* Drain complete batches, stop on stale listings or a failed deletion. */
        for (int pass=0; pass<16; ++pass) {
            int n = dav_list_history(cfg, title_id, hist, VCS_DAV_MAX_HISTORY, cancel_flag);
            if (!vcs_history_confirmed(hist,n,snapshot)) { cleanup_ok=0; break; }
            if (n<=cfg->max_history) break;
            if (pass==15) { cleanup_ok=0; break; }
            int removed=0;
            for (int i=cfg->max_history; i<n; ++i) {
                if (!vcs_can_prune(hist,n,cfg->max_history,i,snapshot) ||
                    !strcmp(hist[i].rel_path,check.latest_path)) continue;
                if (!dav_delete(cfg, hist[i].rel_path, cancel_flag)) cleanup_ok = 0;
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
    if (progress_cb) progress_cb(1.0f, "上传完成！", userdata);
    return 1;
}

int vcs_dav_download_file(const VcsDavConfig *cfg,
                          const char *remote_rel_path,
                          const char *local_dest_path,
                          const char *expected_sha256,
                          VcsDavProgressFn progress_cb,
                          void *userdata,
                          volatile int *cancel_flag,
                          char *err_buf,
                          size_t err_cap) {
    SceUID fd = sceIoOpen(local_dest_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) {
        sceClibSnprintf(err_buf, err_cap, "无法创建本地临时下载文件");
        return 0;
    }

    char url[512];
    build_url(cfg, remote_rel_path, url, sizeof(url));

    HttpRespSink s;
    memset(&s, 0, sizeof(s));
    s.out_fd     = fd;
    s.prog_cb    = progress_cb;
    s.prog_ud    = userdata;
    s.prog_stage = "正在从WebDAV下载存档...";

    int ok = http_do_request(cfg, "GET", url, NULL, NULL, 0, NULL, 0,
                             &s, NULL, NULL, NULL, cancel_flag, err_buf, err_cap);
    if (sceIoClose(fd) < 0) {
        ok = 0;
        snprintf(err_buf, err_cap, "下载文件写入失败");
    }

    if (!ok) {
        sceIoRemove(local_dest_path);
        return 0;
    }
    if (s.http_status != 200) {
        sceIoRemove(local_dest_path);
        sceClibSnprintf(err_buf, err_cap, "云端存档不存在或下载失败 (HTTP %d)", s.http_status);
        return 0;
    }

    char snapshot_sha[65];
    if (!expected_sha256) expected_sha256 = vcs_snapshot_digest(remote_rel_path, snapshot_sha);
    if (expected_sha256 && expected_sha256[0]) {
        if (progress_cb) progress_cb(0.90f, "正在校验 SHA-256 完整性...", userdata);
        char actual[65];
        if (!vcs_sha256_file(local_dest_path, actual) || strcmp(actual, expected_sha256) != 0) {
            sceIoRemove(local_dest_path);
            sceClibSnprintf(err_buf, err_cap, "SHA-256 校验失败，已中止覆盖本机存档");
            return 0;
        }
    }
    return 1;
}
