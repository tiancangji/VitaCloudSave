#ifndef VCS_UPLOAD_LOCK_H
#define VCS_UPLOAD_LOCK_H
#include "cloud_save.h"
#ifndef VCS_MOCK_LOCK_IO
#include <psp2/io/fcntl.h>
#include <psp2/kernel/rng.h>
#endif

/* Both clients already hold the same per-title local operation descriptor.
 * Keep the random operation id until the DAV guard is confirmed gone.
 * No account data, server address or save data goes into this file. */
typedef struct {
    char local[96],dir[64],id[17];
} VcsUploadLock;

typedef struct {
    int (*inspect)(void *);
    int (*create)(void *,const char *,int);
    int (*remove)(void *,const char *);
} VcsLockOps;

static inline int vcs_forget_lock(const VcsUploadLock *lock) {
    int rc=sceIoRemove(lock->local);
    return rc>=0 || (unsigned)rc==0x80010002U;
}

static inline int vcs_release_upload(VcsUploadLock *lock,VcsCloudWriter *w,const VcsLockOps *ops) {
    int state=ops->inspect(w->ctx);
    if (state==VCS_OWNER_UNKNOWN) state=ops->inspect(w->ctx);
    if (state!=VCS_OWNER_MINE || !ops->remove(w->ctx,lock->dir)) return 0;
    return vcs_forget_lock(lock);
}

static inline int vcs_acquire_upload(VcsUploadLock *lock,VcsCloudWriter *w,VcsClaim *claim,
                                     const VcsLockOps *ops,const char *tid,char *err,size_t cap) {
    snprintf(lock->dir,sizeof(lock->dir),"%s/vcs-publish.lock/",tid);
    snprintf(lock->local,sizeof(lock->local),"ux0:data/VitaCloudSave/upload-%s.pending",tid);
    int resume_empty=0;
    SceUID fd=sceIoOpen(lock->local,SCE_O_RDONLY,0);
    if (fd>=0) {
        int n=sceIoRead(fd,lock->id,sizeof(lock->id));
        if (sceIoClose(fd)<0 || n!=16) goto local_error;
        lock->id[16]=0;
        for (int i=0;i<16;++i)
            if (!lock->id[i] || !strchr("0123456789abcdef",lock->id[i])) goto local_error;
        vcs_claim_init(claim,lock->dir,lock->id);
        int state=ops->inspect(w->ctx);
        if (state==VCS_OWNER_MINE) {
            if (!vcs_release_upload(lock,w,ops)) goto unresolved;
        } else if (state==VCS_OWNER_ABSENT) {
            /* A crash between MKCOL and MOVE may have left a bare directory.
             * Reuse it only through another no-overwrite owner claim. */
            resume_empty=1;
            if (!vcs_forget_lock(lock)) goto local_error;
        } else if (state==VCS_OWNER_OTHER) goto busy;
        else goto unresolved;
    } else if ((unsigned)fd!=0x80010002U) goto local_error;

    uint64_t nonce;
    if (sceKernelGetRandomNumber(&nonce,sizeof(nonce))<0) goto local_error;
    vcs_claim_id(lock->id,nonce);
    fd=sceIoOpen(lock->local,SCE_O_WRONLY|SCE_O_CREAT|SCE_O_EXCL,0777);
    if (fd<0) goto local_error;
    int n=sceIoWrite(fd,lock->id,16);
    if (sceIoClose(fd)<0 || n!=16) {
        vcs_forget_lock(lock);
        goto local_error;
    }
    char dir[64];
    snprintf(dir,sizeof(dir),"%s/vcs-publish.lock",tid);
    int created=ops->create(w->ctx,dir,resume_empty);
    if (created<0) { vcs_forget_lock(lock); goto busy; }
    if (!created) goto unresolved;
    if (vcs_claim_writer(w,claim,lock->dir,lock->id)) return 1;
    /* The MOVE may have completed even if its reply was lost. Do not
     * proceed with a cancelled upload, and never DELETE an unowned guard. */
    int state=ops->inspect(w->ctx);
    if (state==VCS_OWNER_MINE && vcs_release_upload(lock,w,ops)) {
        snprintf(err,cap,"上传未开始，已清理本次写入锁");
        return 0;
    }
    if (state==VCS_OWNER_OTHER) { vcs_forget_lock(lock); goto busy; }
unresolved:
    snprintf(err,cap,"写入锁未确认，已保留记录，联网后重新上传时会核对");
    return 0;
busy:
    snprintf(err,cap,"未取得写入权，请检查其他设备及 vcs-publish.lock");
    return 0;
local_error:
    snprintf(err,cap,"本机上传记录无法读写，请检查存储卡及 upload-%.9s.pending",tid);
    return 0;
}
#endif
