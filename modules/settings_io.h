#ifndef VCS_SETTINGS_IO_H
#define VCS_SETTINGS_IO_H
#include <psp2/io/fcntl.h>
#include <stdlib.h>
#include "settings.h"

static inline int vcs_load_settings(VcsSettings *cfg) {
    vcs_settings_defaults(cfg);
    SceUID fd=sceIoOpen(VCS_CONFIG_PATH,SCE_O_RDONLY,0);
    if (fd<0) fd=sceIoOpen(VCS_CONFIG_PATH ".bak",SCE_O_RDONLY,0);
    if (fd<0) return 0;
    char *buf=(char *)malloc(4097);
    if (!buf) { sceIoClose(fd); return -1; }
    int n=0,r=0;
    while (n<4096 && (r=sceIoRead(fd,buf+n,4096-n))>0) n+=r;
    buf[n]=0;
    int ok=sceIoClose(fd)>=0 && r>=0 && vcs_parse_settings(cfg,buf,n);
    free(buf);
    return ok ? 1 : -1;
}
#endif
