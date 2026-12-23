#ifndef VCS_GAME_STATE_H
#define VCS_GAME_STATE_H

#include <string.h>

/* AppMgr enumerates app IDs, but TITLE_ID is a process parameter. Only
 * accept a canonical app0 installation directory as independent evidence. */
static inline int vcs_valid_running_id(const char *id) {
    if (!id || strlen(id)!=9) return 0;
    for (int i=0;i<9;++i)
        if (!(id[i]>='A' && id[i]<='Z') && !(id[i]>='a' && id[i]<='z') &&
            !(id[i]>='0' && id[i]<='9')) return 0;
    return 1;
}

static inline const char *vcs_app0_title(char *path) {
    const char *p=strchr(path,':');
    if (!p) return NULL;
    if (p-path==3) {
        if (strncmp(path,"ux0",3) && strncmp(path,"vs0",3) && strncmp(path,"ur0",3)) return NULL;
    } else if (p-path!=4 || strncmp(path,"gro0",4)) return NULL;
    ++p;
    if (*p=='/') ++p;
    if (strncmp(p,"app/",4)) return NULL;
    p+=4;
    size_t n=strlen(path);
    if (path[n-1]=='/') path[n-1]=0;
    return vcs_valid_running_id(p) ? p : NULL;
}

static inline int vcs_scan_running(const char *target, void (*log_fn)(const char *,...)) {
    SceInt32 ids[16]={0};
    int cap=16;
    int count=sceAppMgrGetRunningAppIdListForShell(ids,cap);
    /* On 3.65 a list query can fail with SCE_KERNEL_ERROR_NO_MEMORY.
     * A smaller result is useful only if complete or it contains the target. */
    if ((unsigned)count==0x8002710BU) {
        cap=8;
        count=sceAppMgrGetRunningAppIdListForShell(ids,cap);
    }
    log_fn("[game] list cap=%d rc=0x%08X",cap,(unsigned)count);
    if (count<0 || count>cap) return -1;
    int unknown=count==cap;
    for (int i=0;i<count;++i) {
        char id[64]={0};
        SceUID pid=sceAppMgrGetProcessIdByAppIdForShell(ids[i]);
        int rc=pid>0 ? sceAppMgrAppParamGetString(pid,12,id,sizeof(id)) : -1;
        id[sizeof(id)-1]=0;
        const char *title=rc>=0 && vcs_valid_running_id(id) ? id : NULL;
        char path[292]={0};
        if (!title) {
            int prc=sceAppMgrGetRawPathOfApp0ByAppIdForShell(ids[i],path);
            path[sizeof(path)-1]=0;
            if (prc>=0) title=vcs_app0_title(path);
            log_fn("[game] app=%08X pid=%08X param=%08X app0=%08X resolved=%d",
                   (unsigned)ids[i],(unsigned)pid,(unsigned)rc,(unsigned)prc,title!=NULL);
        }
        if (!title) unknown=1;
        else if (!strcmp(target,title)) return 1;
    }
    return unknown ? -1 : 0;
}

static inline int vcs_running_state(const char *target, void (*log_fn)(const char *,...)) {
    if (!vcs_valid_running_id(target)) return -1;
    /* This SDK predates the SCE_APPMGR_ERROR_NOT_FOUND enum. Only this
     * specific result means AppMgr has no process context for the title. */
    const unsigned not_found=0x80802012U;
    char name[32]={0};
    memcpy(name,target,9);
    SceUID pid=-1;
    int rc=sceAppMgrGetIdByName(&pid,name);
    if (rc==0 && pid>0) return 1;
    if ((unsigned)rc==not_found) return 0;

    /* Shell can also query the named context. Do not interpret reserved
     * state fields from the older SDK, or treat a failed lookup as closed. */
    SceAppMgrAppState info={0};
    int irc=sceAppMgrGetAppInfo(name,&info);
    log_fn("[game] by_name=0x%08X pid=0x%08X info=0x%08X",
           (unsigned)rc,(unsigned)pid,(unsigned)irc);
    if (rc<0 && (unsigned)irc==not_found) return 0;
    int state=vcs_scan_running(target,log_fn);
    /* A closing process can vanish between enumeration and PID lookup.
     * Rescan once without sleeping on the Shell UI thread. */
    if (state<0) state=vcs_scan_running(target,log_fn);
    /* A live context or a malformed success cannot be cleared by a list
     * that missed it during a launch/exit transition. */
    if (state==0 && (irc==0 || rc==0)) return -1;
    return state;
}
#endif
