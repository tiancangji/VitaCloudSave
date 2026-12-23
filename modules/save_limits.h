#ifndef VCS_SAVE_LIMITS_H
#define VCS_SAVE_LIMITS_H

#include <stdint.h>
#include <string.h>

#define VCS_MAX_BYTES (128U * 1024U * 1024U)
#define VCS_MAX_CD_BYTES (256U * 1024U)
#define VCS_MAX_NAME 254U
#define VCS_MAX_DEPTH 10

/* Keep the newest N entries even when PROPFIND enumerates oldest first.
 * Each record starts with its filename. Discard duplicates. */
static inline int vcs_history_slot(void *items, size_t stride, int *count, int cap, const char *name) {
    if (cap <= 0) return -1;
    char *base = (char *)items;
    int i = 0;
    while (i < *count && strcmp(base + i * stride, name) > 0) ++i;
    if (i >= cap || (i < *count && !strcmp(base + i * stride, name))) return -1;
    if (*count < cap) ++*count;
    if (i + 1 < *count)
        memmove(base + (i+1)*stride, base + i*stride, (*count-i-1)*stride);
    return i;
}

static inline int vcs_auto_backup_name(const char *name) {
    if (strlen(name) != 31 || strncmp(name, "pre_restore_", 12) ||
        name[20] != '_' || strcmp(name + 27, ".zip")) return 0;
    for (int i = 12; i < 27; ++i)
        if (i != 20 && (name[i] < '0' || name[i] > '9')) return 0;
    return 1;
}

/* Automatic recovery ZIPs must remain visible even if a directory has
 * more manual ZIPs than the UI can display. Each group sorts newest name first. */
static inline int vcs_backup_slot(void *items,size_t stride,int *count,int cap,const char *name) {
    char *base=(char *)items;
    int i=0,automatic=vcs_auto_backup_name(name);
    while (i<*count) {
        const char *old=base+i*stride;
        int cmp=vcs_auto_backup_name(old)-automatic;
        if (!cmp) cmp=strcmp(old,name);
        if (!cmp) return -1;
        if (cmp<0) break;
        ++i;
    }
    if (i>=cap) return -1;
    if (*count<cap) ++*count;
    if (i+1<*count) memmove(base+(i+1)*stride,base+i*stride,(*count-i-1)*stride);
    return i;
}

/* Compare archive paths by component: parents sort before their descendants.
 * Names refer to the ZIP directory or libzip and need no individual copies. */
typedef struct { const char *name; unsigned len; int dir; } VcsPath;
static inline unsigned vcs_fold(unsigned c) {
    return c == '/' ? 1 : (c >= 'A' && c <= 'Z' ? c + 32 : c);
}
static inline int vcs_path_cmp(VcsPath a, VcsPath b) {
    for (unsigned i=0; i<a.len && i<b.len; ++i) {
        int d = (int)vcs_fold((unsigned char)a.name[i]) - (int)vcs_fold((unsigned char)b.name[i]);
        if (d) return d;
    }
    return (int)a.len - (int)b.len;
}
static inline int vcs_path_conflict(VcsPath a, VcsPath b) {
    if (a.len > b.len || (a.len < b.len && (a.dir || b.name[a.len] != '/'))) return 0;
    b.len = a.len;
    return vcs_path_cmp(a,b) == 0;
}
static inline int vcs_insert_path(VcsPath *list, int n, const char *name, unsigned len) {
    if (!name || !len || len > VCS_MAX_NAME) return 0;
    int dir = name[len-1] == '/';
    VcsPath p = {name, len-dir, dir};
    int l=0, r=n;
    while (l < r) {
        int m=(l+r)/2;
        if (vcs_path_cmp(list[m],p)<0) l=m+1;
        else r=m;
    }
    if ((l && vcs_path_conflict(list[l-1], p)) || (l<n && vcs_path_conflict(p, list[l]))) return 0;
    if (l<n) memmove(list+l+1,list+l,(n-l)*sizeof(*list));
    list[l]=p;
    return 1;
}

static inline int vcs_valid_entry(const char *name) {
    if (!name || !*name || strlen(name) > VCS_MAX_NAME) return 0;
    int depth = 0;
    const char *start = name;
    for (const char *p = name; ; ++p) {
        if (*p == '\\' || *p == ':') return 0;
        if (*p && *p != '/') continue;
        size_t len = (size_t)(p - start);
        if (!len || (len == 1 && start[0] == '.') ||
            (len == 2 && start[0] == '.' && start[1] == '.')) return 0;
        if (!*p) return 1;
        if (++depth > VCS_MAX_DEPTH) return 0;
        if (!p[1]) return 1;
        start = p + 1;
    }
}

#endif
