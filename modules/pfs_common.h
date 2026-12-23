#ifndef VCS_PFS_COMMON_H
#define VCS_PFS_COMMON_H

typedef struct {
    const char *process_titleid;
    const char *path;
    const char *desired_mount_point;
    const void *klicensee;
    char *mount_point;
    int id;
} VcsMountIdArgs;

int vcsKernelMountById(VcsMountIdArgs *args);
int vcsUserMountById(VcsMountIdArgs *args);

#endif /* VCS_PFS_COMMON_H */
