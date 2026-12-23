#include <psp2kern/kernel/cpu.h>
#include <psp2kern/kernel/modulemgr.h>
#include <psp2kern/kernel/sysmem.h>
#include <psp2kern/kernel/threadmgr.h>
#include <taihen.h>

#include <stdint.h>
#include <string.h>

#include "../pfs_common.h"

int module_get_export_func(SceUID pid, const char *modname, uint32_t libnid, uint32_t funcnid, uintptr_t *func);
int module_get_offset(SceUID pid, SceUID modid, int segidx, size_t offset, uintptr_t *addr);

static int _vcsKernelMountById(VcsMountIdArgs *args) {
    int res;

    void *(*sceAppMgrFindProcessInfoByPid)(void *data, SceUID pid) = NULL;
    int (*sceAppMgrMountById)(SceUID pid, void *info, int id, const char *titleid, const char *path,
                              const char *desired_mount_point, const void *klicensee, char *mount_point) = NULL;
    int (*_ksceKernelGetModuleInfo)(SceUID pid, SceUID modid, SceKernelModuleInfo *info) = NULL;

    tai_module_info_t tai_info;
    tai_info.size = sizeof(tai_module_info_t);
    if (taiGetModuleInfoForKernel(KERNEL_PID, "SceAppMgr", &tai_info) < 0)
        return (int)0x80010002U;

    switch (tai_info.module_nid) {
        case 0x94CEFE4B: /* 3.55 retail */
        case 0xDFBC288C: /* 3.57 retail */
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x2DE1, (uintptr_t *)&sceAppMgrFindProcessInfoByPid);
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x19E15, (uintptr_t *)&sceAppMgrMountById);
            break;

        case 0xDBB29DB7: /* 3.60 retail */
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x2DE1, (uintptr_t *)&sceAppMgrFindProcessInfoByPid);
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x19B51, (uintptr_t *)&sceAppMgrMountById);
            break;

        case 0x1C9879D6: /* 3.65 retail */
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x2DE1, (uintptr_t *)&sceAppMgrFindProcessInfoByPid);
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x19E61, (uintptr_t *)&sceAppMgrMountById);
            break;

        case 0x54E2E984: /* 3.67 retail */
        case 0xC3C538DE: /* 3.68 retail */
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x2DE1, (uintptr_t *)&sceAppMgrFindProcessInfoByPid);
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x19E6D, (uintptr_t *)&sceAppMgrMountById);
            break;

        case 0x321E4852: /* 3.69 retail */
        case 0x700DA0CD: /* 3.70 retail */
        case 0xF7846B4E: /* 3.71 retail */
        case 0xA8E80BA8: /* 3.72 retail */
        case 0xB299D195: /* 3.73 retail */
        case 0x10B42F75: /* 3.74 retail */
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x2DE9, (uintptr_t *)&sceAppMgrFindProcessInfoByPid);
            module_get_offset(KERNEL_PID, tai_info.modid, 0, 0x19E95, (uintptr_t *)&sceAppMgrMountById);
            break;

        default:
            return (int)0x80010026U;
    }

    if (!sceAppMgrFindProcessInfoByPid || !sceAppMgrMountById)
        return (int)0x80010003U;

    res = module_get_export_func(KERNEL_PID, "SceKernelModulemgr",
                                 0xC445FA63, 0xD269F915, (uintptr_t *)&_ksceKernelGetModuleInfo);
    if (res < 0) {
        res = module_get_export_func(KERNEL_PID, "SceKernelModulemgr",
                                     0x92C9FFC2, 0xDAA90093, (uintptr_t *)&_ksceKernelGetModuleInfo);
    }
    if (res < 0)
        return res;

    SceKernelModuleInfo mod_info;
    mod_info.size = sizeof(SceKernelModuleInfo);
    res = _ksceKernelGetModuleInfo(KERNEL_PID, tai_info.modid, &mod_info);
    if (res < 0)
        return res;

    uintptr_t appmgr_data_addr = (uintptr_t)mod_info.segments[1].vaddr;
    SceUID process_id = ksceKernelGetProcessId();

    void *info = sceAppMgrFindProcessInfoByPid((void *)(appmgr_data_addr + 0x500), process_id);
    if (!info)
        return -1;

    char process_titleid[12];
    char path[256];
    char desired_mount_point[16];
    char mount_point[16];
    char klicensee[16];

    memset(process_titleid, 0, sizeof(process_titleid));
    memset(path, 0, sizeof(path));
    memset(desired_mount_point, 0, sizeof(desired_mount_point));
    memset(mount_point, 0, sizeof(mount_point));
    memset(klicensee, 0, sizeof(klicensee));

    if (args->process_titleid)
        ksceKernelStrncpyUserToKernel(process_titleid, args->process_titleid, 11);
    if (args->path)
        ksceKernelStrncpyUserToKernel(path, args->path, 255);
    if (args->desired_mount_point)
        ksceKernelStrncpyUserToKernel(desired_mount_point, args->desired_mount_point, 15);
    if (args->klicensee)
        ksceKernelMemcpyUserToKernel(klicensee, args->klicensee, 0x10);

    res = sceAppMgrMountById(process_id,
                             (uint8_t *)info + 0x580,
                             args->id,
                             args->process_titleid ? process_titleid : NULL,
                             args->path ? path : NULL,
                             args->desired_mount_point ? desired_mount_point : NULL,
                             args->klicensee ? klicensee : NULL,
                             mount_point);

    if (args->mount_point)
        ksceKernelStrncpyKernelToUser(args->mount_point, mount_point, 15);

    return res;
}

int vcsKernelMountById(VcsMountIdArgs *args) {
    uint32_t state;
    ENTER_SYSCALL(state);

    VcsMountIdArgs k_args;
    int res = ksceKernelMemcpyUserToKernel(&k_args, args, sizeof(k_args));
    if (res >= 0) res = ksceKernelRunWithStack(0x2000, (void *)_vcsKernelMountById, &k_args);

    EXIT_SYSCALL(state);
    return res;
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
