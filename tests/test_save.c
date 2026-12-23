/* Portable regression tests. No network or saves required. */
#include "../modules/cloud_save.h"

#include "../native_ui/session.h"

#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
#define SHA "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define SNAP "20261223_123456_" SHA ".zip"
#define TITLE "PCSE00011"
#include "../modules/server.h"
#define STAGE TITLE "/vcs-publish.lock/save.zip"
#define TEMP TITLE "/vcs-publish.lock/meta.tmp"
#define ZIP TITLE "/history/" SNAP
#define META TITLE "/latest.meta.json"
#define MIRROR TITLE "/latest.zip"
typedef struct {
    int fail, step, error, deleted, reads, retry, code, owners;
    VcsMetadata wanted, before;
} Mock;
static int step(Mock *m,int n,int correct) {
    if (m->step!=n || !correct) m->error=1;
    ++m->step;
    return !(m->fail & (1<<n));
}
static int zip_put(void *ctx,const char *path,int mirror) {
    return step(ctx,mirror?6:0,!strcmp(path,mirror?MIRROR:STAGE));
}
static int meta_put(void *ctx,const char *path,const char *json,size_t n,const char *condition) {
    Mock *m=ctx;
    if (!vcs_parse_meta(json,n,TITLE,&m->wanted)) m->error=1;
    if (!strcmp(path,TEMP)) return step(m,1,!condition);
    int extra=m->before.exists && m->before.etag[0]!='"';
    const char *expected=!m->before.exists ? "If-None-Match: *" :
        !extra ? "If-Match: \"old\"" :
        m->before.modified[0] ? "If-Unmodified-Since: Wed, 23 Dec 2026 09:15:19 GMT" : NULL;
    if (strcmp(path,META) || m->reads!=1+extra || m->step!=5 ||
        (!!expected!=!!condition) || (expected && strcmp(condition,expected))) m->error=1;
    ++m->retry;
    return !(m->fail&512);
}
static int transfer(void *ctx,const char *method,const char *src,const char *dst) {
    Mock *m=ctx;
    if (m->step==2) return step(m,2,!strcmp(method,"MOVE")&&!strcmp(src,STAGE)&&!strcmp(dst,ZIP)) ? 201 : 0;
    if (m->step==4) return step(m,4,!strcmp(method,"MOVE")&&!strcmp(src,TEMP)&&!strcmp(dst,META)) ? 204 : m->code;
    return step(m,5,m->reads==1+m->retry+(m->owners==2) && !strcmp(method,"COPY")&&!strcmp(src,ZIP)&&!strcmp(dst,MIRROR)) ? 204 : 0;
}
static int fetch(void *ctx,const char *tid,VcsMetadata *out) {
    Mock *m=ctx;
    if (strcmp(tid,TITLE) || m->step!=5) m->error=1;
    ++m->reads;
    if (m->fail&128) return 0;
    *out=(m->fail&256) && (!m->retry || (m->fail&1024)) ? m->before : m->wanted;
    if (m->reads==2 && (m->fail&2048)) ++out->size;
    return 1;
}
static int owns(void *ctx) {
    Mock *m=ctx;
    ++m->owners;
    return !(m->fail&4096) && !(m->owners==2 && (m->fail&8192));
}
#define LOCK TITLE "/vcs-publish.lock/"
#define CLAIM LOCK "claim-0123456789abcdef.tmp"
static int claim_put(void *ctx,const char *path,const char *json,size_t len,const char *cond) {
    return step(ctx,0,!strcmp(path,CLAIM) && !strcmp(json,"{\"owner\":\"0123456789abcdef\"}") &&
                strlen(json)==len && cond && !strcmp(cond,"If-None-Match: *"));
}
static int claim_move(void *ctx,const char *method,const char *src,const char *dst) {
    return step(ctx,1,!strcmp(method,"MOVE") && !strcmp(src,CLAIM) &&
               !strcmp(dst,LOCK "owner.json") && vcs_no_overwrite(dst)) ? 201 : 409;
}
static int verify(void *ctx,const char *path) { return step(ctx,3,!strcmp(path,ZIP)); }
static int discard(void *ctx,const char *path) {
    Mock *m=ctx;
    if (m->step!=4 || strcmp(path,ZIP)) m->error=1;
    ++m->deleted;
    return 1;
}
typedef int SceInt32;
typedef int SceUID;
typedef struct { unsigned char data[128]; } SceAppMgrAppState;
static int game_mode, scans, last_pid, named, info_calls;
static int sceAppMgrGetIdByName(int *pid,const char *name) {
    ++named;
    if (strcmp(name,TITLE)) return -1;
    if (game_mode==9) { *pid=107; return 0; }
    if (game_mode==10) return (int)0x80802012U;
    if (game_mode==16) { *pid=0; return 0; }
    return -1;
}
static int sceAppMgrGetAppInfo(const char *name,SceAppMgrAppState *info) {
    ++info_calls;
    if (game_mode==11 && !strcmp(name,TITLE)) return (int)0x80802012U;
    if (game_mode==15) return 0;
    return -1;
}
static int sceAppMgrGetRunningAppIdListForShell(int *ids,int n) {
    ++scans;
    ids[0]=7; ids[1]=9;
    if (game_mode>=9 && game_mode<=14) {
        if (n>8 || game_mode<13) return (int)0x8002710BU;
        return game_mode==13 ? 0 : n;
    }
    if (game_mode==15 || game_mode==16) return 0;
    if (game_mode==1) return -1;
    if (game_mode==2 || game_mode==18) return n;
    if (game_mode==3 && scans>1) return 0;
    return game_mode==4 ? 2 : 1;
}
static int sceAppMgrGetProcessIdByAppIdForShell(int id) { return id+100; }
static int sceAppMgrAppParamGetString(int pid,int k,char *buf,size_t n) {
    last_pid=pid;
    if (k!=12 || n<10) return -1;
    if ((pid==109 && (game_mode==4 || game_mode==18)) || game_mode==0) { memcpy(buf,TITLE,10); return 0; }
    if (game_mode==5 || game_mode==2 || game_mode==14) { memcpy(buf,"PCSE00012",10); return 0; }
    return -1;
}
static int sceAppMgrGetRawPathOfApp0ByAppIdForShell(int id,char *path) {
    if (game_mode==6) { memcpy(path,"ux0:/app/" TITLE "/",sizeof("ux0:/app/" TITLE "/")); return 0; }
    if (game_mode==7) { memcpy(path,"ux0:app/PCSE00012",sizeof("ux0:app/PCSE00012")); return 0; }
    if (game_mode==17) { memcpy(path,"gro0:app/" TITLE,sizeof("gro0:app/" TITLE)); return 0; }
    if (game_mode==8) { memcpy(path,"ux0:bad/PCSE00012",sizeof("ux0:bad/PCSE00012")); return 0; }
    return -1;
}
static void test_log(const char *fmt,...) {}
#include "../modules/game_state.h"

#include "test_sync.h"

static int test_meta_strings(void) {
    char text[32];
    const char *end=vcs_read_text("\"\\u0041\\u00e9\\u4E2D\\ud83D\\uDE80\"!",text,11);
    CHECK(end && *end=='!' && !strcmp(text,"A\xc3\xa9\xe4\xb8\xad\xf0\x9f\x9a\x80"));
    CHECK(!vcs_read_text("\"\\u0041\\u00e9\\u4E2D\\ud83D\\uDE80\"",text,10));
    CHECK(vcs_read_text("\"\\b\\f\\n\\r\\t\\\"\\\\\\/\"",text,sizeof(text)));
    CHECK(!strcmp(text,"\b\f\n\r\t\"\\/"));
    CHECK(vcs_read_text("\"\\uDBFF\\uDFFF\"",text,5) && !strcmp(text,"\xf4\x8f\xbf\xbf"));
    CHECK(vcs_read_text("\"\"",text,1) && !*text);
    CHECK(!vcs_read_text("\"\"",text,0));
    const char *bad[]={"\"\\u0000\"","\"\\uDC00\"","\"\\uD800\"","\"\\uD800\\u0001\"",
        "\"\\uD800\\uDC","\"\\u12","\"\\u123Z\"","\"\\x\"","\"raw\n\"","\"\\",
        "\"\x80\"","\"\xc0\x80\"","\"\xe0\x80\x80\"","\"\xf0\x80\x80\x80\"",
        "\"\xed\xa0\x80\"","\"\xf4\x90\x80\x80\"","\"\xf0\x9f","\"\xc2\""};
    for (unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);++i)
        CHECK(!vcs_read_text(bad[i],text,sizeof(text)));
    #define BASE_META "{\"title_id\":\"" TITLE "\",\"size\":42,\"file_count\":1,\"updated_at\":9,\"sha256\":\"" SHA "\""
    const char escaped[]=BASE_META ",\"dev\\u0069ce\":\"\\u8bbe\\u5907\",\"title\":\"\\u4E2D\\ud83d\\ude80\"}";
    const char raw[]=BASE_META ",\"device\":\"\xe8\xae\xbe\xe5\xa4\x87\",\"title\":\"\xe4\xb8\xad\xf0\x9f\x9a\x80\"}";
    const char duplicate[]=BASE_META ",\"\\u0073ize\":42}";
    const char nul[]=BASE_META ",\"device\":\"x\\u0000y\"}";
    const char invalid_path[]=BASE_META ",\"snapshot\":\"\\u002e\\u002e\\u002fx\"}";
    #undef BASE_META
    VcsMetadata a,b;
    CHECK(vcs_parse_meta(escaped,sizeof(escaped)-1,TITLE,&a));
    CHECK(vcs_parse_meta(raw,sizeof(raw)-1,TITLE,&b));
    CHECK(vcs_same_version(&a,&b) && !strcmp(a.device,b.device) && !strcmp(a.title,b.title));
    CHECK(!vcs_parse_meta(duplicate,sizeof(duplicate)-1,TITLE,&a));
    CHECK(!vcs_parse_meta(nul,sizeof(nul)-1,TITLE,&a));
    CHECK(!vcs_parse_meta(invalid_path,sizeof(invalid_path)-1,TITLE,&a));
    return 0;
}

int main(void) {
    int meta_rc=test_meta_strings();
    if (meta_rc) return meta_rc;
    int sync_rc=test_sync();
    if (sync_rc) return sync_rc;
    char id[17];
    vcs_claim_id(id,0x0123456789abcdefULL);
    CHECK(!strcmp(id,"0123456789abcdef"));
    for (int i=0;i<4;++i) {
        Mock m={.fail=i==3 ? 4096 : i};
        VcsCloudWriter w={.ctx=&m,.put_meta=claim_put,.transfer=claim_move,.owns=owns};
        VcsClaim claim;
        CHECK(vcs_claim_writer(&w,&claim,LOCK,"0123456789abcdef")==(!i));
        CHECK(!m.error && m.step==(i==1 ? 1 : 2));
    }
    CHECK(vcs_no_overwrite(ZIP) && !vcs_no_overwrite(META));
    char date[30]={0};
    const char *modified="Last-Modified: Wed, 23 Dec 2026 09:15:19 GMT\r\n";
    vcs_date_header(date,modified,strlen(modified));
    CHECK(!strcmp(date,"Wed, 23 Dec 2026 09:15:19 GMT"));
    vcs_date_header(date,modified,strlen(modified));
    CHECK(date[0]=='!');
    vcs_date_header(date,"HTTP/1.1 200",12);
    CHECK(!date[0]);
    const char *bad_date="Last-Modified: Wed, 23 Dec 2026 09:15:19 G\r\n";
    vcs_date_header(date,bad_date,strlen(bad_date));
    CHECK(date[0]=='!');
    int states[]={1,-1,-1,0,1,0,1,0,-1,1,0,0,-1,0,-1,-1,-1,1,1};
    for (game_mode=0;game_mode<(int)(sizeof(states)/sizeof(states[0]));++game_mode) {
        scans=named=info_calls=0;
        CHECK(vcs_running_state(TITLE,test_log)==states[game_mode]);
        CHECK(named==1);
        if (game_mode==9 || game_mode==10) CHECK(scans==0 && info_calls==0);
        if (game_mode==11) CHECK(scans==0 && info_calls==1);
        if (game_mode==12) CHECK(scans==4);
        if (game_mode==13) CHECK(scans==2);
        if (!game_mode) CHECK(last_pid==107);
        if (game_mode==3) CHECK(scans==2);
    }
    CHECK(vcs_running_state("",test_log)<0);
    char tag[128]={0};
    const char *line="ETag: \"strong\"\r\n";
    vcs_meta_header(tag,line,strlen(line));
    CHECK(!strcmp(tag,"\"strong\""));
    vcs_meta_header(tag,line,strlen(line));
    CHECK(tag[0]=='!');
    vcs_meta_header(tag,"HTTP/1.1 200",12);
    CHECK(!tag[0]);
    vcs_meta_header(tag,"eTag: W/\"x\"",11);
    CHECK(tag[0]=='!');
    tag[0]=0;
    vcs_meta_header(tag,"ETag: \"x\r\nZ\"",12);
    CHECK(tag[0]=='!');
    VcsSession session = {0};
    for (unsigned i = 1; i <= 1000; ++i) {
        CHECK(vcs_on_tap(&session) == VCS_SHOW && session.generation == i);
        CHECK(vcs_on_tap(&session) == VCS_FOCUS);
        if (i & 1) {
            CHECK(!vcs_on_close(&session));
            CHECK(vcs_on_tap(&session) == VCS_DEFER);
        }
        CHECK(vcs_on_loaded(&session) == (int)(i & 1));
        CHECK(vcs_on_close(&session) && !vcs_on_close(&session));
        CHECK(vcs_on_tap(&session) == VCS_DEFER);
        CHECK(vcs_on_tap(&session) == VCS_DEFER);
        CHECK(vcs_on_unloaded(&session) && !session.queued && session.phase == VCS_IDLE);
    }
    CHECK(vcs_on_tap(&session) == VCS_SHOW && !vcs_on_loaded(&session));
    CHECK(vcs_on_close(&session) && !vcs_on_unloaded(&session));
    char rows[3][2];
    int count = 0;
    for (const char *p = "acbdeeb"; *p; ++p) {
        char item[2] = {*p, 0};
        int slot = vcs_history_slot(rows, sizeof(*rows), &count, 3, item);
        if (slot >= 0) memcpy(rows[slot], item, 2);
    }
    CHECK(count == 3 && !strcmp(rows[0],"e") && !strcmp(rows[1],"d") && !strcmp(rows[2],"c"));
    CHECK(vcs_auto_backup_name("pre_restore_20261223_042359.zip"));
    CHECK(!vcs_auto_backup_name("pre_restore_custom.zip"));
    CHECK(!vcs_auto_backup_name("pre_restore_20261223_04A359.zip"));
    char buf[256];
    CHECK(vcs_valid_entry("dir/a..b"));
    CHECK(vcs_valid_entry("a/b/c/d/e/f/g/h/i/j/file"));
    CHECK(!vcs_valid_entry("a/b/c/d/e/f/g/h/i/j/k/file"));
    CHECK(!vcs_valid_entry("a/../b"));
    CHECK(!vcs_valid_entry("/root"));
    CHECK(!vcs_valid_entry("ux0:dir"));
    CHECK(!vcs_valid_entry("a//b"));
    CHECK(!vcs_valid_entry("a\\b"));
    CHECK(!vcs_valid_entry("a/./b"));
    for (int i = 0; i < 255; i++) buf[i] = 'x';
    buf[255] = 0;
    CHECK(!vcs_valid_entry(buf));
    buf[254] = 0;
    CHECK(vcs_valid_entry(buf));
    char hex[65];
    CHECK(vcs_snapshot_digest(TITLE "/history/" SNAP, hex) && !strcmp(hex, SHA));
    CHECK(!vcs_snapshot_digest(TITLE "/history/20261222_010101.zip", hex));
    CHECK(vcs_build_url(buf, sizeof(buf), "https://dav/a%20b/", "/a b#/", "dir/c%d"));
    CHECK(!strcmp(buf, "https://dav/a%20b/a%20b%23/dir/c%25d"));
    CHECK(!vcs_build_url(buf, 18, "https://dav", "root", "dir/c") && !buf[0]);
    CHECK(vcs_snapshot_name("20201223_122222.zip"));
    CHECK(vcs_latest_path(buf, sizeof(buf), TITLE, "", SHA));
    CHECK(!strcmp(buf, TITLE "/latest.zip"));
    CHECK(vcs_latest_path(buf, sizeof(buf), TITLE, SNAP, SHA));
    CHECK(!strcmp(buf, TITLE "/history/" SNAP));
    CHECK(!vcs_latest_path(buf, 8, TITLE, SNAP, SHA));
    CHECK(!vcs_latest_path(buf, sizeof(buf), TITLE, SNAP, ""));
    CHECK(!vcs_latest_path(buf, sizeof(buf), TITLE, "../" SNAP, SHA));
    CHECK(!vcs_latest_path(buf, sizeof(buf), TITLE, SNAP,
        "1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    VcsPath paths[5];
    CHECK(vcs_insert_path(paths,0,"data/a",6));
    CHECK(!vcs_insert_path(paths,1,"Data/A",6));
    CHECK(!vcs_insert_path(paths,1,"DATA",4));
    CHECK(vcs_insert_path(paths,1,"DATA/",5));
    CHECK(!vcs_insert_path(paths,2,"data/a/b",8));
    CHECK(vcs_insert_path(paths,2,"data/x",6));
    CHECK(vcs_server_url("https://test:443/one"));
    CHECK(!vcs_server_url("http://test"));
    CHECK(!vcs_server_url("https://user@test"));
    const char *json="{\"title_id\":\"" TITLE "\",\"size\":42,\"file_count\":1,\"updated_at\":9,"
        "\"sha256\":\"" SHA "\",\"snapshot\":\"" SNAP "\",\"time_basis\":\"UTC\"}";
    VcsMetadata meta;
    CHECK(vcs_parse_meta(json,strlen(json),TITLE,&meta) && meta.utc && meta.exists && meta.size==42);
    CHECK(!vcs_parse_meta(json,strlen(json),"PCSE00012",&meta));
    CHECK(!vcs_parse_meta(json,strlen(json)-1,TITLE,&meta));
    CHECK(!vcs_parse_meta("{}",2,TITLE,&meta));
    const char *xml="<D:multistatus xmlns:D=\"DAV:\"><D:response><D:href>/history/" SNAP
        "</D:href><D:propstat><D:prop><D:getcontentlength>42</D:getcontentlength>"
        "</D:prop></D:propstat></D:response></D:multistatus>";
    VcsSnapshot item;
    CHECK(vcs_history_xml(xml,TITLE,&item,1)==1 && item.size==42 && !strcmp(item.rel_path,ZIP));
    CHECK(!vcs_history_warning(&meta,&item,1));
    VcsMetadata legacy=meta;
    memcpy(legacy.latest_path,MIRROR,sizeof(MIRROR));
    legacy.sha256[0]='1';
    CHECK(vcs_history_warning(&legacy,&item,1));
    CHECK(!vcs_history_warning(&legacy,&item,0));
    CHECK(vcs_history_confirmed(&item,1,SNAP));
    CHECK(!vcs_history_confirmed(&item,0,SNAP));
    CHECK(!vcs_history_confirmed(&item,-1,SNAP));
    CHECK(!vcs_history_confirmed(&item,1,"20200101_000000.zip"));
    CHECK(vcs_history_xml("<multistatus><response>",TITLE,&item,1)<0);
    CHECK(vcs_history_xml("<multistatus><response><href>/dir/</href></response></multistatus>",TITLE,&item,1)==0);
    for (int mask=0;mask<256;mask++) {
        Mock m={.fail=mask};
        VcsCloudWriter w={&m,zip_put,meta_put,transfer,verify,discard,fetch,owns};
        int result=vcs_publish(&w,TITLE,SNAP,json,strlen(json),&m.before);
        CHECK(!m.error);
        CHECK(m.deleted==((mask&15)==8));
        CHECK(m.step==((mask&1)?1:(mask&2)?2:(mask&8)?4:(mask&128)?5:(mask&32)?7:6));
        CHECK(result==((mask&3)?VCS_PUBLISH_FAILED:(mask&8)?((mask&4)?VCS_MOVE_FAILED:VCS_PUBLISH_FAILED):
                (mask&128)?VCS_COMMIT_UNCONFIRMED:(mask&96)==96?VCS_MIRROR_FAILED:VCS_PUBLISHED));
    }
    for (int i=0;i<20;++i) {
        Mock m={.fail=16|256,.code=409};
        VcsCloudWriter w={&m,zip_put,meta_put,transfer,verify,discard,fetch,owns};
        if (i!=0) {
            m.before=meta;
            --m.before.updated_at;
            if (i!=1 && i<11) memcpy(m.before.etag,"\"old\"",6);
        }
        if (i==2) m.code=403;
        if (i==3) m.code=429;
        if (i==4) m.code=0;
        if (i==5) m.fail|=512|1024;
        if (i==6) m.fail|=512;
        if (i==7) m.before.size++;
        if (i==8) m.code=405;
        if (i==9) m.code=204;
        if (i==10) m.code=401;
        if (i==11) memcpy(m.before.modified,"Wed, 23 Dec 2026 09:15:19 GMT",30);
        if (i==12) m.fail|=2048; /* changed between the two GETs */
        if (i==13) m.fail|=4096; /* claim lost before MOVE */
        if (i==14) m.fail|=8192; /* claim lost after 409 */
        if (i==15) m.code=412;
        if (i==16) m.before.modified[0]='!';
        if (i==17) m.fail|=512|1024;
        VcsMetadata prior=m.before;
        if (i==7) --prior.size;
        if (i==18) memcpy(prior.etag,"\"old\"",6);
        if (i==19) memcpy(prior.modified,"Wed, 23 Dec 2026 09:15:19 GMT",30);
        int result=vcs_publish(&w,TITLE,SNAP,json,strlen(json),&prior);
        CHECK(!m.error && !m.deleted);
        int committed=i==0 || i==1 || i==6 || i==8 || i==11;
        CHECK(m.retry==(committed || i==5 || i==17));
        CHECK(result==(committed ? VCS_PUBLISHED :
              (i==5 || i==17) ? VCS_PUT_UNCONFIRMED :
              (i==7 || i==12 || i>=18) ? VCS_VERSION_CHANGED :
              (i==13 || i==14) ? VCS_LOST_CLAIM : VCS_COMMIT_UNCONFIRMED));
        CHECK(m.step==(committed ? 6 : i==13 ? 4 : 5));
    }
    return 0;
}
