#ifndef VCS_NATIVE_SHARED_H
#define VCS_NATIVE_SHARED_H

#include <psp2/types.h>
#include <stdint.h>

#define VCS_UI_MODULE_PATH  "ux0:data/VitaCloudSave/vitacloud_ui_216.suprx"
#define VCS_CONFIG_PATH     "ux0:data/VitaCloudSave/config.ini"
#define VCS_NATIVE_LOG      "ux0:data/VitaCloudSave/native_ui.log"

#define VCS_UI_ABI 0x56435327U

/* Only value data and SceShell-owned callback pointers cross the module boundary. */
typedef struct {
    char title_id[16];
    void *shell_unload_cb;
    void *shell_param;
} VcsNativeLaunchArg;

typedef int (*VcsSubmit)(const VcsNativeLaunchArg *request);
typedef struct {
    uint32_t abi;
    VcsSubmit *submit;
} VcsUiBootstrap;

#endif /* VCS_NATIVE_SHARED_H */
