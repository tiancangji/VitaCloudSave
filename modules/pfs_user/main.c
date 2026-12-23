#include <psp2/kernel/modulemgr.h>
#include "../pfs_common.h"

int vcsUserMountById(VcsMountIdArgs *args) {
    return vcsKernelMountById(args);
}

int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));
int module_start(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    return SCE_KERNEL_STOP_SUCCESS;
}
