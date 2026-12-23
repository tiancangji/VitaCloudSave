#ifndef VCS_LOG_LIMIT_H
#define VCS_LOG_LIMIT_H
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
static inline void vcs_rotate_log(const char *path, const char *old) {
    SceIoStat st;
    if (sceIoGetstat(path,&st)>=0 && st.st_size>=512*1024) {
        sceIoRemove(old);
        sceIoRename(path,old);
    }
}
#endif
