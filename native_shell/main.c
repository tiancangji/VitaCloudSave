#include "../modules/log_limit.h"
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/threadmgr.h>
#include <taihen.h>

#include <stdint.h>

#include "../native_ui/native_shared.h"

#define NID_SYSMOD_LOAD_INTERNAL_WITH_ARG   0xC3C26339
#define NID_PAF_PLUGIN_LOAD_ASYNC           0xF702E40A
#define LIB_SCE_PAF_TOPLEVEL                0x4D9A9DD0
#define SCE_SYSMODULE_INTERNAL_PAF          0x80000008U

typedef struct {
    const char *ptr;
    uint32_t    count;
    uint32_t    alloc;
} RawPafString;

typedef struct {
    RawPafString name;                      /* +0x00 */
    RawPafString caller_name;               /* +0x0C */
    void        *set_param_func;            /* +0x18 */
    void        *init_func;                 /* +0x1C */
    void        *start_func;                /* +0x20 */
    void        *stop_func;                 /* +0x24 */
    void        *exit_func;                 /* +0x28 */
    RawPafString resource_file;             /* +0x2C */
    uint8_t     *resource_data;             /* +0x38 */
    uint32_t     resource_data_size;        /* +0x3C */
    int32_t      locale;                    /* +0x40 */
    uint32_t     private_heap_size;         /* +0x44 */
    void        *private_heap;              /* +0x48 */
    uint32_t     decode_heap_size;          /* +0x4C */
    void        *decode_heap;               /* +0x50 */
    void        *surface_pool;              /* +0x54 */
    int32_t      draw_priority;             /* +0x58 */
    uint32_t     arguments_raw[3];          /* +0x5C */
    RawPafString module_file;               /* +0x68 */
    int32_t      module_interface_version;  /* +0x74 */
    int32_t      module_option;             /* +0x78 */
    int32_t      option;                    /* +0x7C */
    void        *notify_callback;           /* +0x80 */
    void        *unload_callback;           /* +0x84 */
    void        *param;                     /* +0x88 */
} RawInitParam;

typedef struct RawMapNode {
    struct RawMapNode *parent;
    struct RawMapNode *left;
    struct RawMapNode *right;
    RawPafString       key;
    uint32_t           val_words[6];
} RawMapNode;

static SceUID         g_hook_sysmod = -1;
static tai_hook_ref_t g_ref_sysmod;
static SceUID         g_hook_load_async = -1;
static tai_hook_ref_t g_ref_load_async;
static int            g_paf_hooked = 0;
static VcsSubmit g_submit;
static volatile int g_loading;

static void shell_log(const char *msg) {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/VitaCloudSave", 0777);
    vcs_rotate_log(VCS_NATIVE_LOG, VCS_NATIVE_LOG ".1");
    SceUID fd = sceIoOpen(VCS_NATIVE_LOG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    if (fd >= 0) {
        sceIoWrite(fd, msg, sceClibStrnlen(msg, 384));
        sceIoWrite(fd, "\n", 1);
        sceIoClose(fd);
    }
}

static const char *safe_paf_str(const RawPafString *s) {
    if (!s || !s->ptr || s->count > 512)
        return "";
    return s->ptr;
}

static int is_valid_tid9(const char *s) {
    if (!s)
        return 0;
    for (int i = 0; i < 4; i++) {
        if (!(s[i] >= 'A' && s[i] <= 'Z'))
            return 0;
    }
    for (int i = 4; i < 9; i++) {
        if (!(s[i] >= '0' && s[i] <= '9'))
            return 0;
    }
    return 1;
}

static int extract_title_id_from_args(const RawInitParam *ip, char out_tid[16]) {
    out_tid[0] = '\0';
    const RawMapNode *head = (const RawMapNode *)(uintptr_t)ip->arguments_raw[0];
    uint32_t count = ip->arguments_raw[1];
    if (!head || count == 0 || count > 16)
        return 0;

    const RawMapNode *cands[3] = { head->parent, head->left, head->right };
    for (int i = 0; i < 3; i++) {
        const RawMapNode *n = cands[i];
        if (!n || n == head)
            continue;
        if (sceClibStrcmp(safe_paf_str(&n->key), "title_id") != 0)
            continue;

        /* Check both possible Argument layouts for string ptr (word[1] or word[2]) */
        for (int w = 1; w <= 3; w++) {
            uintptr_t addr = (uintptr_t)n->val_words[w];
            if (addr >= 0x81000000U && addr <= 0x90000000U) {
                const char *s = (const char *)addr;
                if (is_valid_tid9(s)) {
                    sceClibMemcpy(out_tid, s, 9);
                    out_tid[9] = '\0';
                    return 1;
                }
            }
        }
    }
    return 0;
}

static void hook_plugin_load_async(const RawInitParam *ip, void (*cb)(void *), int flags) {
    if (ip) {
        const char *name = safe_paf_str(&ip->name);
        const char *res  = safe_paf_str(&ip->resource_file);
        if (sceClibStrstr(name, "online_storage") || sceClibStrstr(res, "online_storage")) {
            VcsNativeLaunchArg arg;
            sceClibMemset(&arg, 0, sizeof(arg));
            if (extract_title_id_from_args(ip, arg.title_id)) {
                arg.shell_unload_cb = ip->unload_callback;
                arg.shell_param = ip->param;
                VcsSubmit submit = __atomic_load_n(&g_submit, __ATOMIC_ACQUIRE);
                if (!submit && __sync_bool_compare_and_swap(&g_loading, 0, 1)) {
                    submit = __atomic_load_n(&g_submit, __ATOMIC_ACQUIRE);
                    if (!submit) {
                        VcsUiBootstrap boot = { VCS_UI_ABI, &submit };
                        SceUID mod = sceKernelLoadStartModule(VCS_UI_MODULE_PATH, sizeof(boot), &boot, 0, NULL, NULL);
                        if (mod < 0) submit = NULL;
                        __atomic_store_n(&g_submit, submit, __ATOMIC_RELEASE);
                        shell_log(submit ? "[shell 2.1.6] resident UI ready" : "[shell 2.1.6] UI unavailable");
                    }
                    __sync_lock_release(&g_loading);
                }
                /* Only consume the original request after the UI has queued it. */
                if (submit && submit(&arg)) return;
            }
            shell_log("[shell 2.1.6] request not accepted, passing through");
        }
    }
    TAI_CONTINUE(void, g_ref_load_async, ip, cb, flags);
}

static int hook_sysmod_load_internal_arg(uint32_t id, SceSize args, void *argp, void *option) {
    int res = TAI_CONTINUE(int, g_ref_sysmod, id, args, argp, option);
    if (res >= 0 && id == SCE_SYSMODULE_INTERNAL_PAF && !g_paf_hooked) {
        g_hook_load_async = taiHookFunctionImport(&g_ref_load_async, TAI_MAIN_MODULE,
                                                  LIB_SCE_PAF_TOPLEVEL, NID_PAF_PLUGIN_LOAD_ASYNC,
                                                  hook_plugin_load_async);
        g_paf_hooked = g_hook_load_async >= 0;
    }
    return res;
}

int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));
int module_start(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    g_hook_sysmod = taiHookFunctionImport(&g_ref_sysmod, TAI_MAIN_MODULE, TAI_ANY_LIBRARY,
                                          NID_SYSMOD_LOAD_INTERNAL_WITH_ARG, hook_sysmod_load_internal_arg);
    return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    if (g_hook_load_async >= 0) taiHookRelease(g_hook_load_async, g_ref_load_async);
    if (g_hook_sysmod >= 0)     taiHookRelease(g_hook_sysmod, g_ref_sysmod);
    return SCE_KERNEL_STOP_SUCCESS;
}
