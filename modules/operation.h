#ifndef VCS_OPERATION_H
#define VCS_OPERATION_H
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <stdio.h>
#include <string.h>
/* The descriptor owns the exclusion, not the presence of the file.
 * Keep the inode in place. Process exit releases the descriptor. */
static inline int vcs_begin_operation(const char *tid) {
    if (!tid || strlen(tid)!=9) return -1;
    char path[128];
    sceIoMkdir("ux0:data/VitaCloudSave", 0777);
    snprintf(path, sizeof(path), "ux0:data/VitaCloudSave/sync-%.9s.lock", tid);
    return sceIoOpen(path, SCE_O_RDWR | SCE_O_CREAT | SCE_O_FDEXCL | SCE_O_WRLOCK, 0777);
}
#endif
