#ifndef VCS_READBACK_H
#define VCS_READBACK_H
#include <mbedtls/sha256.h>
#include "cloud_save.h"
typedef struct { mbedtls_sha256_context sha; uint64_t left; } VcsReadback;
static inline int vcs_verify_init(VcsReadback *v,uint64_t size) {
    v->left=size;
    mbedtls_sha256_init(&v->sha);
    return mbedtls_sha256_starts(&v->sha,0)==0;
}
static inline int vcs_verify_feed(VcsReadback *v,const void *data,size_t n) {
    if (n>v->left || mbedtls_sha256_update(&v->sha,data,n)) return 0;
    v->left-=n;
    return 1;
}
static inline int vcs_verify_finish(VcsReadback *v,const char *rel,int ok) {
    unsigned char digest[32];
    char hex[65];
    ok=ok && !v->left && vcs_snapshot_digest(rel,hex) && !mbedtls_sha256_finish(&v->sha,digest);
    mbedtls_sha256_free(&v->sha);
    const char *digits="0123456789abcdef";
    for (int i=0;ok && i<32;i++)
        ok=hex[2*i]==digits[digest[i]>>4] && hex[2*i+1]==digits[digest[i]&15];
    return ok;
}
#endif
