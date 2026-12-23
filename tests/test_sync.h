/* Extra ARM regression cases. Use the production receipt and DAV logic with
 * an in-memory local file and simulated owner responses. */
#include "../modules/settings.h"
#define VCS_MOCK_LOCK_IO
#define SCE_O_RDONLY 1
#define SCE_O_WRONLY 2
#define SCE_O_CREAT 4
#define SCE_O_EXCL 8
static char receipt[17];
static int receipt_len,guard_state,guard_deletes,guard_resumed,fail_remove;
static int sceIoOpen(const char *p,int flags,int mode) {
    if (flags==SCE_O_RDONLY) return receipt_len ? 1 : (int)0x80010002U;
    return receipt_len ? -1 : 1;
}
static int sceIoRead(int fd,char *p,int n) { memcpy(p,receipt,receipt_len); return receipt_len; }
static int sceIoWrite(int fd,const char *p,int n) { memcpy(receipt,p,n); return receipt_len=n; }
static int sceIoClose(int fd) { return 0; }
static int sceIoRemove(const char *p) { receipt_len=0; return 0; }
static int sceKernelGetRandomNumber(void *p,size_t n) {
    uint64_t tick=0x0123456789abcdefULL;
    memcpy(p,&tick,n); return 0;
}
#include "../modules/upload_lock.h"
static int inspect_guard(void *ctx) { return guard_state; }
static int make_guard(void *ctx,const char *dir,int resume) { guard_resumed=resume; return 1; }
static int drop_guard(void *ctx,const char *dir) {
    ++guard_deletes;
    return !fail_remove && !strcmp(dir,LOCK);
}

#define OLD "20261223_160000_" SHA ".zip"
#define NEXT "20261223_090000_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.zip"
#define PRIOR "20261223_085900_" SHA ".zip"
#define PROP(fn,when,code) "<d:response><d:href>/history/" fn "</d:href><d:propstat><d:prop>" \
    "<d:getlastmodified>" when "</d:getlastmodified></d:prop><d:status>HTTP/1.1 " code \
    "</d:status></d:propstat></d:response>"
static int test_sync(void) {
    const char *xml="<d:multistatus>"
        PROP(OLD,"Wed, 23 Dec 2026 08:00:00 GMT","200 OK")
        PROP(NEXT,"Wed, 23 Dec 2026 09:00:00 GMT","200 OK")
        PROP(PRIOR,"Wed, 23 Dec 2026 08:59:00 GMT","200 OK")
        PROP("20261223_175900.zip","Wed, 23 Dec 2026 09:59:00 GMT","404 Not Found")
        "</d:multistatus>";
    VcsSnapshot a[4];
    CHECK(vcs_history_xml(xml,TITLE,a,4)==4);
    CHECK(!strcmp(a[0].filename,NEXT) && !strcmp(a[1].filename,PRIOR));
    CHECK(!strcmp(a[2].filename,OLD) && a[3].modified==0);
    CHECK(a[0].modified-a[2].modified==3600);
    CHECK(vcs_can_prune(a,4,2,2,NEXT) && !vcs_can_prune(a,4,2,1,NEXT));
    CHECK(!vcs_can_prune(a,4,2,3,NEXT) && !vcs_can_prune(a,4,2,2,OLD));
    CHECK(!vcs_can_prune(a,4,2,2,"none"));
    a[2].modified=a[1].modified;
    CHECK(!vcs_can_prune(a,4,2,2,NEXT));
    CHECK(vcs_history_xml(xml,TITLE,a,2)==2 && !strcmp(a[1].filename,PRIOR));
    CHECK(vcs_http_time("Thu, 01 Jan 1970 00:00:01 GMT",29)==1);
    CHECK(vcs_http_time("Thu, 29 Feb 2024 00:00:00 GMT",29)==1709164800U);
    CHECK(!vcs_http_time("Sat, 29 Feb 2025 00:00:00 GMT",29));
    CHECK(!vcs_http_time("Wed, 23 Dec 2026 26:00:00 GMT",29));
    VcsMetadata published={.exists=1,.utc=1};
    memcpy(published.latest_path,TITLE "/history/" NEXT,sizeof(TITLE "/history/" NEXT));
    memcpy(published.sha256,NEXT+16,64);
    CHECK(!vcs_history_warning(&published,a,2));

    char rows[16][40]={0};
    int count=0;
    for (int i=0;i<16;++i) {
        char name[]="zA.zip"; name[1]+=i;
        int at=vcs_backup_slot(rows,40,&count,16,name);
        CHECK(at>=0); memcpy(rows[at],name,sizeof(name));
    }
    const char *names[]={"pre_restore_20261223_171519.zip","pre_restore_20261223_181519.zip",
                         "pre_restore_20261223_161519.zip"};
    for (int i=0;i<3;++i) {
        int at=vcs_backup_slot(rows,40,&count,16,names[i]);
        CHECK(at>=0); memcpy(rows[at],names[i],32);
    }
    CHECK(count==16 && !strcmp(rows[0],names[1]) && !strcmp(rows[2],names[2]));
    CHECK(vcs_backup_slot(rows,40,&count,16,"zzzz.zip")==3);

    VcsSettings cfg;
    char data[]="\xEF\xBB\xBFwebdav_url=https://dav.example/ \r\nremote_root=  \rusername= test\npassword=a=b\nmax_history=20\nverify_ssl=0";
    CHECK(vcs_parse_settings(&cfg,data,sizeof(data)-1));
    CHECK(!strcmp(cfg.remote_root,"VitaCloudSave") && !strcmp(cfg.webdav_url,"https://dav.example"));
    CHECK(!strcmp(cfg.password,"a=b") && cfg.max_history==20 && !cfg.verify_ssl);
    char custom[]="remote_root=folder///";
    CHECK(vcs_parse_settings(&cfg,custom,sizeof(custom)-1) && !strcmp(cfg.remote_root,"folder"));
    char server_root[]="remote_root=/";
    CHECK(vcs_parse_settings(&cfg,server_root,sizeof(server_root)-1) && !strcmp(cfg.remote_root,"/"));
    char no_url[]="username=test";
    CHECK(!vcs_parse_settings(&cfg,no_url,sizeof(no_url)-1));
    char empty_url[]="webdav_url=  \npassword=test";
    CHECK(!vcs_parse_settings(&cfg,empty_url,sizeof(empty_url)-1));
    char invalid[]="verify_ssl=x";
    CHECK(!vcs_parse_settings(&cfg,invalid,sizeof(invalid)-1));

    VcsUploadLock lock;
    VcsClaim claim;
    Mock m={.fail=1};
    VcsCloudWriter w={.ctx=&m,.put_meta=claim_put,.transfer=claim_move,.owns=owns};
    const VcsLockOps ops={inspect_guard,make_guard,drop_guard};
    char err[200];
    guard_state=VCS_OWNER_ABSENT;
    CHECK(!vcs_acquire_upload(&lock,&w,&claim,&ops,TITLE,err,sizeof(err)));
    CHECK(receipt_len==16 && !guard_deletes && !m.error);
    m=(Mock){0};
    CHECK(vcs_acquire_upload(&lock,&w,&claim,&ops,TITLE,err,sizeof(err)));
    CHECK(guard_resumed && !m.error);
    CHECK(vcs_owner_state(&claim,1,200,claim.body,strlen(claim.body))==VCS_OWNER_MINE);
    CHECK(vcs_owner_state(&claim,1,200,"other",5)==VCS_OWNER_OTHER);
    CHECK(vcs_owner_state(&claim,0,404,NULL,0)==VCS_OWNER_UNKNOWN);
    CHECK(vcs_owner_state(&claim,1,404,NULL,0)==VCS_OWNER_ABSENT);
    guard_state=VCS_OWNER_OTHER;
    CHECK(!vcs_release_upload(&lock,&w,&ops) && !guard_deletes);
    CHECK(!vcs_acquire_upload(&lock,&w,&claim,&ops,TITLE,err,sizeof(err)) && !guard_deletes);
    guard_state=VCS_OWNER_UNKNOWN;
    CHECK(!vcs_acquire_upload(&lock,&w,&claim,&ops,TITLE,err,sizeof(err)) && !guard_deletes);
    guard_state=VCS_OWNER_MINE;
    fail_remove=1;
    CHECK(!vcs_release_upload(&lock,&w,&ops) && receipt_len==16 && guard_deletes==1);
    fail_remove=0;
    m=(Mock){0};
    CHECK(vcs_acquire_upload(&lock,&w,&claim,&ops,TITLE,err,sizeof(err)) && guard_deletes==2);
    CHECK(vcs_release_upload(&lock,&w,&ops) && !receipt_len && guard_deletes==3);
    m=(Mock){.fail=4096};
    CHECK(!vcs_acquire_upload(&lock,&w,&claim,&ops,TITLE,err,sizeof(err)));
    CHECK(!m.error && guard_deletes==4 && !receipt_len);
    return 0;
}
