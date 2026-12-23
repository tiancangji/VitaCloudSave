#ifndef VCS_SETTINGS_H
#define VCS_SETTINGS_H
#include <string.h>

typedef struct {
    char webdav_url[256], remote_root[64], username[128], password[128], device_name[64];
    int max_history, verify_ssl;
} VcsSettings;

static inline void vcs_settings_defaults(VcsSettings *cfg) {
    memset(cfg,0,sizeof(*cfg));
    memcpy(cfg->webdav_url,"https://dav.jianguoyun.com/dav",sizeof("https://dav.jianguoyun.com/dav"));
    memcpy(cfg->remote_root,"VitaCloudSave",sizeof("VitaCloudSave"));
    memcpy(cfg->device_name,"PSVita-3.65",sizeof("PSVita-3.65"));
    cfg->max_history=5;
    cfg->verify_ssl=1;
}

static inline char *vcs_trim_field(char *s) {
    while (*s==' ' || *s=='\t') ++s;
    size_t n=strlen(s);
    while (n && (s[n-1]==' ' || s[n-1]=='\t')) s[--n]=0;
    return s;
}

/* Decode the same bytes in the application and in SceShell. The input is
 * writable and NUL terminated. Do not infer a server for a partial config. */
static inline int vcs_parse_settings(VcsSettings *out,char *text,size_t size) {
    VcsSettings cfg;
    vcs_settings_defaults(&cfg);
    if (size>=4096 || strlen(text)!=size) return 0;
    if (size>=3 && !strncmp(text,"\xEF\xBB\xBF",3)) text+=3;
    int has_url=0;
    while (*text) {
        char *key=text;
        while (*text && *text!='\n' && *text!='\r') ++text;
        if (*text) *text++=0;
        key=vcs_trim_field(key);
        if (!*key || *key=='#' || *key==';' || *key=='[') continue;
        char *val=strchr(key,'=');
        if (!val) continue;
        *val++=0;
        key=vcs_trim_field(key);
        val=vcs_trim_field(val);
        if (!strcmp(key,"max_history")) {
            unsigned n=0;
            for (;*val;++val) {
                if (*val<'0' || *val>'9') return 0;
                n=n*10+(*val-'0');
                if (n>20) return 0;
            }
            if (!n) return 0;
            cfg.max_history=(int)n;
            continue;
        }
        if (!strcmp(key,"verify_ssl")) {
            if (strcmp(val,"0") && strcmp(val,"1")) return 0;
            cfg.verify_ssl=val[0]=='1';
            continue;
        }
        char *dst;
        size_t cap;
        if (!strcmp(key,"webdav_url")) {
            dst=cfg.webdav_url; cap=sizeof(cfg.webdav_url); has_url=1;
        } else if (!strcmp(key,"username")) {
            dst=cfg.username; cap=sizeof(cfg.username);
        } else if (!strcmp(key,"password")) {
            dst=cfg.password; cap=sizeof(cfg.password);
        } else if (!strcmp(key,"remote_root")) {
            dst=cfg.remote_root; cap=sizeof(cfg.remote_root);
            if (!*val) val=(char *)"VitaCloudSave";
        } else if (!strcmp(key,"device_name")) {
            dst=cfg.device_name; cap=sizeof(cfg.device_name);
        } else continue;
        size_t n=strlen(val);
        if (n>=cap) return 0;
        memcpy(dst,val,n+1);
    }
    if ((!has_url || !cfg.webdav_url[0]) && (cfg.username[0] || cfg.password[0])) return 0;
    size_t n=strlen(cfg.webdav_url);
    while (n && cfg.webdav_url[n-1]=='/') cfg.webdav_url[--n]=0;
    n=strlen(cfg.remote_root);
    while (n>1 && cfg.remote_root[n-1]=='/') cfg.remote_root[--n]=0;
    *out=cfg;
    return 1;
}
#endif
