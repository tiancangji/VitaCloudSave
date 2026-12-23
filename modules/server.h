#ifndef VCS_SERVER_H
#define VCS_SERVER_H
#include <string.h>
static inline int vcs_server_url(const char *url) {
    if (!url || strncmp(url,"https://",8)) return 0;
    const char *p=url+8, *host=p;
    while (*p && *p!='/' && *p!=':') {
        if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_",*p)) return 0;
        p++;
    }
    if (p==host || p-host>=128) return 0;
    if (*p==':') {
        ++p;
        unsigned port=0;
        while (*p>='0' && *p<='9') {
            port=port*10+(*p++-'0');
            if (port>65535) return 0;
        }
        if (!port || (*p && *p!='/')) return 0;
    }
    for (;*p;++p) if ((unsigned char)*p<=32 || strchr("?#\\",*p)) return 0;
    return 1;
}
#endif
