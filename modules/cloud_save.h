#ifndef VCS_CLOUD_SAVE_H
#define VCS_CLOUD_SAVE_H

#include "save_limits.h"
#include <stdio.h>

/* Legacy: YYYYMMDD_HHMMSS.zip. New: YYYYMMDD_HHMMSS_<sha256>.zip. */
static inline int vcs_hex_digest(const char *sha) {
    if (!sha || strlen(sha) != 64) return 0;
    for (int i = 0; i < 64; ++i)
        if (!strchr("0123456789abcdef", sha[i])) return 0;
    return 1;
}

static inline int vcs_snapshot_name(const char *name) {
    size_t n = strlen(name);
    if ((n != 19 && n != 84) || strcmp(name + n - 4, ".zip")) return 0;
    for (int i = 0; i < 15; ++i)
        if (i == 8 ? name[i] != '_' : (name[i] < '0' || name[i] > '9')) return 0;
    if (n == 19) return 1;
    if (name[15] != '_') return 0;
    for (int i = 16; i < 80; ++i)
        if (!strchr("0123456789abcdef", name[i])) return 0;
    return 1;
}

static inline const char *vcs_snapshot_digest(const char *path, char hex[65]) {
    const char *base = strrchr(path, '/');
    if (!base || strlen(++base) != 84 || !vcs_snapshot_name(base)) return NULL;
    memcpy(hex, base + 16, 64);
    hex[64] = 0;
    return hex;
}

/* The configured server URL is already a URL. Encode only the raw DAV path. */
static inline int vcs_build_url(char *out, size_t cap, const char *url,
                                const char *root, const char *rel) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = strlen(url);
    while (n && url[n - 1] == '/') --n;
    if (!cap) return 0;
    out[0] = 0;
    if (!n || n + 2 > cap) return 0;
    memcpy(out, url, n);
    out[n++] = '/';
    for (int part = 0; part < 2; ++part) {
        const unsigned char *p = (const unsigned char *)(part ? rel : root);
        while (*p == '/') ++p;
        while (*p) {
            unsigned char c = *p++;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || strchr("/._~-", c)) {
                if (n + 1 >= cap) goto overflow;
                out[n++] = c;
            } else {
                if (n + 3 >= cap) goto overflow;
                out[n++] = '%';
                out[n++] = hex[c >> 4];
                out[n++] = hex[c & 15];
            }
        }
        if (!part && out[n - 1] != '/') {
            if (n + 1 >= cap) goto overflow;
            out[n++] = '/';
        }
    }
    out[n] = 0;
    return 1;
overflow:
    out[0] = 0;
    return 0;
}

static inline int vcs_latest_path(char *out, size_t cap, const char *tid,
                                  const char *snapshot, const char *sha) {
    if (!vcs_hex_digest(sha)) return 0;
    if (!snapshot[0])
        return (size_t)snprintf(out, cap, "%s/latest.zip", tid) < cap;
    if (!vcs_snapshot_name(snapshot) || strlen(snapshot) != 84 ||
        strncmp(snapshot + 16, sha, 64)) return 0;
    return (size_t)snprintf(out, cap, "%s/history/%s", tid, snapshot) < cap;
}

typedef struct {
    char filename[96],rel_path[192];
    uint64_t size;
    uint32_t modified; /* Server UTC seconds, zero means unverified time. */
} VcsSnapshot;

/* The same hashed filename format was used with local time and UTC.
 * Only successful DAV getlastmodified properties give a comparable clock. */
static inline uint32_t vcs_http_time(const char *s,size_t n) {
    const char *months="JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *week="SunMonTueWedThuFriSat";
    const char *pattern="aaa, 00 aaa 0000 00:00:00 GMT";
    if (n!=29) return 0;
    for (int i=0;i<29;++i) {
        if (pattern[i]=='0') {
            if (s[i]<'0' || s[i]>'9') return 0;
        } else if (pattern[i]!='a' && pattern[i]!=s[i]) return 0;
    }
    int m=0;
    while (m<12 && strncmp(months+3*m,s+8,3)) ++m;
    int year=0;
    for (int i=12;i<=15;++i) year=year*10+s[i]-'0';
    if (year<1970 || year>2099 || m==12) return 0;
    int d=10*(s[5]-'0')+s[6]-'0',h=10*(s[17]-'0')+s[18]-'0';
    int min=10*(s[20]-'0')+s[21]-'0',sec=10*(s[23]-'0')+s[24]-'0';
    const int mdays[]={31,28,31,30,31,30,31,31,30,31,30,31};
    int leap=(year%4)==0;
    if (d<1 || d>mdays[m]+(m==1 && leap) || h>23 || min>59 || sec>59) return 0;
    unsigned days=(year-1970)*365+(year-1969)/4+d-1;
    for (int i=0;i<m;i++) days+=mdays[i]+(i==1 && leap);
    /* Thursday epoch. Reduce modulo 7 without a division helper in the freestanding ARM tests. */
    unsigned weekday=days+4;
    for (unsigned span=7*8192;span>=7;span>>=1)
        if (weekday>=span) weekday-=span;
    if (strncmp(week+3*weekday,s,3)) return 0;
    return days*86400U+h*3600U+min*60U+sec;
}

static inline int vcs_snapshot_slot(VcsSnapshot *items,int *n,int cap,const char *name,uint32_t stamp) {
    int i=0;
    for (int k=0;k<*n;k++) if (!strcmp(items[k].filename,name)) return -2;
    while (i<*n && (items[i].modified>stamp ||
           (items[i].modified==stamp && strcmp(items[i].filename,name)>0))) ++i;
    if (i>=cap) return -1;
    if (*n<cap) ++*n;
    if (i+1<*n) memmove(items+i+1,items+i,(*n-i-1)*sizeof(*items));
    return i;
}

static inline int vcs_can_prune(const VcsSnapshot *items,int n,int keep,int index,const char *current) {
    if (keep<1 || index<keep || index>=n || !items[index].modified) return 0;
    /* Retain ties at the boundary and anything newer than the commit. */
    if (items[index].modified>=items[keep-1].modified) return 0;
    for (int i=0;i<n;++i)
        if (!strcmp(items[i].filename,current)) return items[index].modified<items[i].modified;
    return 0;
}

/* Limited DAV multistatus reader. Reject truncated documents and partial
 * listings so callers cannot accidentally rotate a subset of history. */
static inline int vcs_history_xml(const char *xml,const char *tid,VcsSnapshot *items,int limit) {
    const char *stack[24], *content[24];
    unsigned lengths[24];
    int depth=0,root=0,seen=0,count=0;
    char href[512]={0};
    uint64_t size=0;
    uint32_t modified=0,candidate=0;
    int property_ok=0,has_date=0;
    const char *p=xml;
    while (*p) {
        if (*p!='<') {
            if (!depth && !strchr(" \n\t\r",*p)) return -1;
            ++p; continue;
        }
        if (!strncmp(p,"<!--",4)) {
            p=strstr(p+4,"-->");
            if (!p) return -1;
            p+=3; continue;
        }
        const char *end=strchr(++p,'>');
        if (!end) return -1;
        if (*p=='?') { p=end+1; continue; }
        int closing=*p=='/';
        p+=closing;
        const char *name=p;
        while (p<end && !strchr("/ \n\r\t",*p)) {
            if (*p==':') name=p+1;
            ++p;
        }
        unsigned len=(unsigned)(p-name);
        if (!len) return -1;
        if (!closing) {
            if (depth>=24) return -1;
            if (!depth && (root++ || len!=11 || strncmp(name,"multistatus",11))) return -1;
            if (depth==1 && len==8 && !strncmp(name,"response",8)) {
                href[0]=0; size=0; modified=0; has_date=0;
            } else if (depth==2 && len==8 && !strncmp(name,"propstat",8)) {
                candidate=0; property_ok=0;
            }
            if (end[-1]!='/') {
                stack[depth]=name; lengths[depth]=len; content[depth]=end+1; depth++;
            }
        } else {
            if (!depth || lengths[depth-1]!=len || strncmp(name,stack[depth-1],len)) return -1;
            --depth;
            const char *v=content[depth];
            const char *last=name;
            while (last>v && last[-1]!='<') last--;
            if (last>v) last--;
            while (v<last && strchr(" \t\r\n",*v)) v++;
            while (v<last && strchr(" \t\r\n",last[-1])) last--;
            if (depth==2 && len==4 && !strncmp(name,"href",4)) {
                if (v>=last || (size_t)(last-v)>=sizeof(href)) return -1;
                memcpy(href,v,last-v); href[last-v]=0;
            } else if (depth==4 && len==15 && !strncmp(name,"getlastmodified",15) &&
                       lengths[2]==8 && !strncmp(stack[2],"propstat",8) &&
                       lengths[3]==4 && !strncmp(stack[3],"prop",4)) {
                if (++has_date==1) candidate=vcs_http_time(v,(size_t)(last-v));
            } else if (depth==3 && len==6 && !strncmp(name,"status",6)) {
                while (v<last && *v!=' ') ++v;
                property_ok=last-v>=4 && !strncmp(v," 200",4) && (last-v==4 || v[4]==' ');
            } else if (depth==2 && len==8 && !strncmp(name,"propstat",8)) {
                if (property_ok && candidate) modified=candidate;
            } else if (len==16 && !strncmp(name,"getcontentlength",16)) {
                for (;v<last && *v>='0' && *v<='9';++v) {
                    if (size>VCS_MAX_BYTES) break;
                    size=size*10+(*v-'0');
                }
            } else if (depth==2 && len==6 && !strncmp(name,"status",6)) {
                while (v<last && *v!=' ') v++;
                if (v+1>=last || v[1]!='2') return -1;
            } else if (depth==1 && len==8 && !strncmp(name,"response",8)) {
                if (!href[0]) return -1;
                ++seen;
                const char *base=strrchr(href,'/');
                base=base ? base+1 : href;
                if (vcs_snapshot_name(base)) {
                    if (has_date!=1) modified=0;
                    int i=vcs_snapshot_slot(items,&count,limit,base,modified);
                    if (i==-2) return -1;
                    if (i>=0) {
                        memcpy(items[i].filename,base,strlen(base)+1);
                        snprintf(items[i].rel_path,sizeof(items[i].rel_path),"%s/history/%s",tid,base);
                        items[i].size=size;
                        items[i].modified=modified;
                    }
                }
            }
        }
        p=end+1;
    }
    return depth || !seen || root!=1 ? -1 : count;
}

/* A fresh commit must be visible before pruning anything. */
static inline int vcs_history_confirmed(const VcsSnapshot *items,int count,const char *current) {
    for (int i=0;i<count;i++) if (!strcmp(items[i].filename,current)) return 1;
    return 0;
}

/* latest.meta.json is a flat object. Reject partial reads, duplicate fields,
 * bad types, trailing garbage and metadata belonging to another game. */
typedef struct {
    int exists;
    uint64_t size;
    int file_count;
    int64_t updated_at;
    char sha256[65], latest_path[128], device[64], title[256];
    int utc;
    char etag[128], modified[30]; /* GET validators, never JSON fields. */
} VcsMetadata;
static inline const char *vcs_ws(const char *p) {
    while (*p && strchr(" \n\r\t",*p)) ++p;
    return p;
}
/* Read one JSON hex quad. The caller has checked that the input is NUL
 * terminated. Stop on the first bad byte, including a premature terminator. */
static inline const char *vcs_hex_quad(const char *p,unsigned *value) {
    unsigned v=0;
    for (int i=0;i<4;++i) {
        unsigned c=(unsigned char)*p++;
        v<<=4;
        if (c>='0' && c<='9') v+=c-'0';
        else if (c>='A' && c<='F') v+=c-'A'+10;
        else if (c>='a' && c<='f') v+=c-'a'+10;
        else return NULL;
    }
    *value=v;
    return p;
}

static inline const char *vcs_read_text(const char *p,char *out,size_t cap) {
    if (!cap || *p++!='"') return NULL;
    size_t n=0;
    while (*p && *p!='"') {
        unsigned c=(unsigned char)*p++;
        if (c<32) return NULL;
        if (c=='\\') {
            c=(unsigned char)*p++;
            switch (c) {
            case '"': case '\\': case '/': break;
            case 'b': c='\b'; break;
            case 'f': c='\f'; break;
            case 'n': c='\n'; break;
            case 'r': c='\r'; break;
            case 't': c='\t'; break;
            case 'u':
                p=vcs_hex_quad(p,&c);
                if (!p || !c) return NULL; /* Embedded NUL cannot be stored in C strings. */
                if (c>=0xd800 && c<=0xdbff) {
                    unsigned low;
                    if (p[0]!='\\' || p[1]!='u') return NULL;
                    p=vcs_hex_quad(p+2,&low);
                    if (!p || low<0xdc00 || low>0xdfff) return NULL;
                    c=0x10000+((c-0xd800)<<10)+(low-0xdc00);
                }
                break;
            default: return NULL;
            }
        } else if (c>=0x80) {
            /* Validate unescaped UTF-8 too, including shortest form. */
            if (c<0xc2 || c>0xf4) return NULL;
            unsigned extra=c<0xe0 ? 1 : c<0xf0 ? 2 : 3;
            c&=0x3f>>extra;
            for (unsigned i=0;i<extra;++i) {
                unsigned b=(unsigned char)*p++;
                if ((b&0xc0)!=0x80) return NULL;
                c=(c<<6)|(b&0x3f);
            }
            if ((extra==2 && c<0x800) || (extra==3 && c<0x10000)) return NULL;
        }
        if ((c>=0xd800 && c<=0xdfff) || c>0x10ffff) return NULL;
        unsigned width=c<0x80 ? 1 : c<0x800 ? 2 : c<0x10000 ? 3 : 4;
        if (width>=cap-n) return NULL;
        for (unsigned i=width-1;i>0;--i) {
            out[n+i]=(char)(0x80|(c&0x3f));
            c>>=6;
        }
        unsigned prefix=width==1 ? 0 : width==2 ? 0xc0 : width==3 ? 0xe0 : 0xf0;
        out[n]=(char)(prefix|c);
        n+=width;
    }
    out[n]=0;
    return *p=='"' ? p+1 : NULL;
}
static inline int vcs_parse_meta(const char *p,size_t len,const char *tid,VcsMetadata *out) {
    VcsMetadata m={0};
    char key[32], value[256], snapshot[96]={0};
    const char *fields[]={"title_id","sha256","size","file_count","updated_at","snapshot","device","title","time_basis"};
    unsigned mask=0;
    if (!p || strlen(p)!=len) return 0;
    p=vcs_ws(p);
    if (*p++!='{') return 0;
    for (;;) {
        p=vcs_read_text(vcs_ws(p),key,sizeof(key));
        if (!p || *(p=vcs_ws(p))!=':') return 0;
        p=vcs_ws(p+1);
        int k=0;
        while (k<9 && strcmp(key,fields[k])) k++;
        if (k==9 || (mask & (1U<<k))) return 0;
        mask|=1U<<k;
        if (k>=2 && k<=4) {
            uint64_t n=0;
            if (*p<'1' || *p>'9') return 0;
            while (*p>='0' && *p<='9') {
                n=n*10+(*p++-'0');
                if (n>0xffffffffULL) return 0;
            }
            if (k==2) { if (n<22 || n>VCS_MAX_BYTES) return 0; m.size=n; }
            if (k==3) { if (n>VCS_MAX_CD_BYTES/46) return 0; m.file_count=(int)n; }
            if (k==4) m.updated_at=(int64_t)n;
        } else {
            p=vcs_read_text(p,value,sizeof(value));
            if (!p) return 0;
            size_t n=strlen(value);
            if (k==0 && strcmp(value,tid)) return 0;
            if (k==1) { if (!vcs_hex_digest(value)) return 0; memcpy(m.sha256,value,65); }
            if (k==5) { if (n!=84) return 0; memcpy(snapshot,value,n+1); }
            if (k==6) { if (n>=sizeof(m.device)) return 0; memcpy(m.device,value,n+1); }
            if (k==7) memcpy(m.title,value,n+1);
            if (k==8) { if (strcmp(value,"UTC")) return 0; m.utc=1; }
        }
        p=vcs_ws(p);
        if (*p=='}') break;
        if (*p++!=',') return 0;
    }
    if (*vcs_ws(p+1) || (mask&31)!=31 ||
        !vcs_latest_path(m.latest_path,sizeof(m.latest_path),tid,snapshot,m.sha256)) return 0;
    m.exists=1;
    *out=m;
    return 1;
}

/* Keep only a single quoted, strong ASCII entity-tag. Also used for curl's
 * non-NUL-terminated header callbacks (including auth/redirect responses). */
static inline void vcs_meta_header(char tag[128], const char *line, size_t len) {
    if (len>=5 && !strncmp(line,"HTTP/",5)) { tag[0]=0; return; }
    if (len<5 || (line[0]|32)!='e' || (line[1]|32)!='t' || (line[2]|32)!='a' ||
        (line[3]|32)!='g' || line[4]!=':') return;
    if (tag[0]) { tag[0]='!'; tag[1]=0; return; }
    tag[0]='!'; tag[1]=0;
    line+=5; len-=5;
    while (len && (*line==' ' || *line=='\t')) { ++line; --len; }
    if (len && line[len-1]=='\n') --len;
    if (len && line[len-1]=='\r') --len;
    while (len && (line[len-1]==' ' || line[len-1]=='\t')) --len;
    if (len<2 || len>=128 || line[0]!='"' || line[len-1]!='"') return;
    for (size_t i=1;i+1<len;++i)
        if (line[i]<'!' || line[i]>'~' || line[i]=='"') return;
    memcpy(tag,line,len);
    tag[len]=0;
}

/* Accept a single IMF-fixdate only. Never forward arbitrary header text. */
static inline void vcs_date_header(char date[30],const char *p,size_t n) {
    if (n>=5 && !strncmp(p,"HTTP/",5)) { date[0]=0; return; }
    const char *key="last-modified:";
    if (n<14) return;
    for (int i=0;i<14;++i) {
        char ch=p[i];
        if (ch>='A' && ch<='Z') ch+='a'-'A';
        if (ch!=key[i]) return;
    }
    if (date[0]) { date[0]='!'; date[1]=0; return; }
    date[0]='!'; date[1]=0;
    p+=14; n-=14;
    while (n && (*p==' ' || *p=='\t')) { ++p; --n; }
    if (n && p[n-1]=='\n') --n;
    if (n && p[n-1]=='\r') --n;
    while (n && (p[n-1]==' ' || p[n-1]=='\t')) --n;
    if (n!=29) return;
    const char *pattern="aaa, 00 aaa 0000 00:00:00 GMT";
    for (int i=0;i<29;++i) {
        if (pattern[i]=='a') {
            if (!(p[i]>='a' && p[i]<='z') && !(p[i]>='A' && p[i]<='Z')) return;
        } else if (pattern[i]=='0') {
            if (p[i]<'0' || p[i]>'9') return;
        } else if (p[i]!=pattern[i]) return;
    }
    memcpy(date,p,29); date[29]=0;
}

static inline int vcs_history_warning(const VcsMetadata *m,const VcsSnapshot *hist,int count) {
    if (!m->exists || count<=0) return 0;
    const char *base=strrchr(m->latest_path,'/');
    if (!base) return 1;
    uint32_t published=0;
    for (int i=0;i<count;++i)
        if (!strcmp(hist[i].filename,base+1)) published=hist[i].modified;
    for (int i=0;i<count;++i) {
        const char *file=hist[i].filename;
        if (strlen(file)==84 && vcs_snapshot_name(file) &&
            (!published || !hist[i].modified || hist[i].modified>=published) &&
            strncmp(file+16,m->sha256,64)) return 1;
    }
    return 0;
}

static inline int vcs_same_version(const VcsMetadata *a,const VcsMetadata *b) {
    return a && b && a->exists==b->exists && (!a->exists ||
        (a->size==b->size && a->file_count==b->file_count && a->utc==b->utc &&
         a->updated_at==b->updated_at && !strcmp(a->sha256,b->sha256) &&
         !strcmp(a->latest_path,b->latest_path) && !strcmp(a->device,b->device) &&
         !strcmp(a->title,b->title)));
}

typedef struct {
    void *ctx;
    int (*put_zip)(void *, const char *path, int mirror);
    int (*put_meta)(void *, const char *path, const char *json, size_t len, const char *condition);
    /* Return HTTP status, or 0 for an incomplete transport. */
    int (*transfer)(void *, const char *method, const char *src, const char *dst);
    int (*verify)(void *,const char *);
    int (*discard)(void *,const char *);
    int (*fetch)(void *,const char *,VcsMetadata *);
    int (*owns)(void *);
} VcsCloudWriter;

/* MKCOL can return 201 for an existing directory. Claim a common file
 * without overwrite before sharing any temporary paths. Only the winner
 * can use the directory or remove it. */
typedef struct {
    char path[80], body[48];
} VcsClaim;

static inline int vcs_no_overwrite(const char *dst) {
    return strstr(dst,"/history/") || strstr(dst,"/vcs-publish.lock/owner.json");
}

static inline void vcs_claim_id(char id[17],uint64_t tick) {
    for (int i=15;i>=0;--i) {
        id[i]="0123456789abcdef"[tick&15];
        tick>>=4;
    }
    id[16]=0;
}

static inline void vcs_claim_init(VcsClaim *claim,const char *dir,const char *id) {
    snprintf(claim->path,sizeof(claim->path),"%sowner.json",dir);
    snprintf(claim->body,sizeof(claim->body),"{\"owner\":\"%s\"}",id);
}

enum { VCS_OWNER_UNKNOWN, VCS_OWNER_MINE, VCS_OWNER_ABSENT, VCS_OWNER_OTHER };

static inline int vcs_owner_state(const VcsClaim *claim,int transport,int code,const char *body,size_t n) {
    if (!transport) return VCS_OWNER_UNKNOWN;
    if (code==404) return VCS_OWNER_ABSENT;
    if (code!=200 || !body || !n) return VCS_OWNER_UNKNOWN;
    return n==strlen(claim->body) && !strncmp(body,claim->body,n) ? VCS_OWNER_MINE : VCS_OWNER_OTHER;
}

static inline int vcs_claim_writer(VcsCloudWriter *w,VcsClaim *claim,const char *dir,const char *id) {
    char tmp[128];
    if (strlen(dir)>48 || strlen(id)!=16) return 0;
    snprintf(tmp,sizeof(tmp),"%sclaim-%s.tmp",dir,id);
    vcs_claim_init(claim,dir,id);
    if (!w->put_meta(w->ctx,tmp,claim->body,strlen(claim->body),"If-None-Match: *")) return 0;
    return w->transfer(w->ctx,"MOVE",tmp,claim->path)==201 && w->owns(w->ctx);
}

enum { VCS_PUBLISH_FAILED, VCS_PUBLISHED, VCS_MIRROR_FAILED, VCS_MOVE_FAILED,
       VCS_COMMIT_UNCONFIRMED, VCS_INVALID_META, VCS_LOST_CLAIM, VCS_VERSION_CHANGED, VCS_PUT_UNCONFIRMED };
static inline int vcs_transfer_ok(int code) {
    return code==200 || code==201 || code==204;
}

/* Caller holds the game's exclusive collection until after reconciliation.
 * A failed MOVE may have succeeded remotely. Never delete an ambiguous ZIP. */
static inline int vcs_publish(VcsCloudWriter *w, const char *tid, const char *snapshot,
                              const char *json, size_t len, const VcsMetadata *prior) {
    char zip[128], stage[96], temp[96], meta[64], mirror[64];
    VcsMetadata wanted,actual;
    if (strlen(tid)>15 || !vcs_snapshot_name(snapshot) || strlen(snapshot)!=84 ||
        !vcs_parse_meta(json,len,tid,&wanted)) return VCS_INVALID_META;
    snprintf(zip, sizeof(zip), "%s/history/%s", tid, snapshot);
    if (strcmp(wanted.latest_path,zip)) return VCS_INVALID_META;
    snprintf(stage, sizeof(stage), "%s/vcs-publish.lock/save.zip", tid);
    snprintf(temp, sizeof(temp), "%s/vcs-publish.lock/meta.tmp", tid);
    snprintf(meta, sizeof(meta), "%s/latest.meta.json", tid);
    snprintf(mirror, sizeof(mirror), "%s/latest.zip", tid);
    if (!w->put_zip(w->ctx, stage, 0) || !w->put_meta(w->ctx, temp, json, len, NULL))
        return VCS_PUBLISH_FAILED;
    int status=w->transfer(w->ctx,"MOVE",stage,zip);
    if (status==401 || status==403 || status==429) return VCS_MOVE_FAILED;
    if (!w->verify(w->ctx,zip)) {
        if (status!=201) return VCS_MOVE_FAILED;
        w->discard(w->ctx,zip);
        return VCS_PUBLISH_FAILED;
    }
    if (!w->owns(w->ctx)) return VCS_LOST_CLAIM;
    status=w->transfer(w->ctx,"MOVE",temp,meta);
    if (!w->fetch(w->ctx,tid,&actual)) return VCS_COMMIT_UNCONFIRMED;
    if (!vcs_same_version(&actual,&wanted)) {
        if (!vcs_same_version(&actual,prior) ||
            (prior->etag[0]=='"' && strcmp(prior->etag,actual.etag)) ||
            (prior->modified[0] && strcmp(prior->modified,actual.modified)))
            return VCS_VERSION_CHANGED;
        if (status!=400 && status!=405 && status!=409 && status!=412 &&
            status!=501 && status!=502) return VCS_COMMIT_UNCONFIRMED;
        char condition[144]={0};
        if (!actual.exists) {
            snprintf(condition,sizeof(condition),"If-None-Match: *");
        } else if (actual.etag[0]=='"') {
            snprintf(condition,sizeof(condition),"If-Match: %s",actual.etag);
        } else {
            /* A conflict on replacing a file with MOVE does not imply
             * that PUT is unsupported. No blind retries on timeouts,
             * changed versions, failed preconditions or lost ownership. */
            if (status!=409 || prior->etag[0]=='"') return VCS_COMMIT_UNCONFIRMED;
            if (!w->owns(w->ctx)) return VCS_LOST_CLAIM;
            VcsMetadata fresh;
            if (!w->fetch(w->ctx,tid,&fresh)) return VCS_COMMIT_UNCONFIRMED;
            if (!vcs_same_version(&fresh,prior) || strcmp(actual.modified,fresh.modified) ||
                strcmp(actual.etag,fresh.etag)) return VCS_VERSION_CHANGED;
            if (fresh.modified[0]=='!') return VCS_COMMIT_UNCONFIRMED;
            if (fresh.modified[0])
                snprintf(condition,sizeof(condition),"If-Unmodified-Since: %s",fresh.modified);
            /* With no usable validators, rely on the verified MOVE:F claim
             * and the two matching reads. Other clients must respect the lock. */
        }
        w->put_meta(w->ctx,meta,json,len,condition[0] ? condition : NULL);
        if (!w->fetch(w->ctx,tid,&actual) || !vcs_same_version(&actual,&wanted))
            return VCS_PUT_UNCONFIRMED;
    }
    status=w->transfer(w->ctx,"COPY",zip,mirror);
    if (status==401 || status==403 || status==429) return VCS_MIRROR_FAILED;
    if (!vcs_transfer_ok(status) && !w->put_zip(w->ctx,mirror,1))
        return VCS_MIRROR_FAILED;
    return VCS_PUBLISHED;
}
#endif
