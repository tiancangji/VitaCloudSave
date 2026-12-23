#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/rtc.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* ScePafStdc heap functions (resolved via libScePaf_stub_weak.a) */
extern void *sce_paf_malloc(size_t size);
extern void *sce_paf_calloc(size_t nmemb, size_t size);
extern void *sce_paf_realloc(void *ptr, size_t size);
extern void  sce_paf_free(void *ptr);

/* Count live allocations made through this shim without changing the PAF
 * allocation layout. This does not include Sony's own UI allocations. */
static int live_blocks, peak_blocks, live_mutexes;
void vcs_shim_stats(int *blocks, int *peak, int *mutexes) {
    *blocks = __atomic_load_n(&live_blocks, __ATOMIC_RELAXED);
    *peak = __atomic_load_n(&peak_blocks, __ATOMIC_RELAXED);
    *mutexes = __atomic_load_n(&live_mutexes, __ATOMIC_RELAXED);
}
static void *record_alloc(void *p) {
    if (p) {
        int count = __atomic_add_fetch(&live_blocks, 1, __ATOMIC_RELAXED);
        int old = __atomic_load_n(&peak_blocks, __ATOMIC_RELAXED);
        while (old < count && !__atomic_compare_exchange_n(&peak_blocks, &old, count,
                0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    }
    return p;
}
void *malloc(size_t size) { return record_alloc(sce_paf_malloc(size ? size : 1)); }
void *calloc(size_t n, size_t size) { return record_alloc(sce_paf_calloc(n ? n : 1, size ? size : 1)); }
void free(void *ptr) {
    if (ptr) {
        __atomic_sub_fetch(&live_blocks, 1, __ATOMIC_RELAXED);
        sce_paf_free(ptr);
    }
}
void *realloc(void *ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (!size) { free(ptr); return NULL; }
    return sce_paf_realloc(ptr, size);
}

/* Memory & String */
void *memcpy(void *dst, const void *src, size_t n) { return sceClibMemcpy(dst, src, n); }
void *memmove(void *dst, const void *src, size_t n) { return sceClibMemmove(dst, src, n); }
void *memset(void *s, int c, size_t n) { return sceClibMemset(s, c, n); }
int   memcmp(const void *a, const void *b, size_t n) { return sceClibMemcmp(a, b, n); }

size_t strlen(const char *s) { return sceClibStrnlen(s, 0x100000); }
int    strcmp(const char *a, const char *b) { return sceClibStrcmp(a, b); }
int    strncmp(const char *a, const char *b, size_t n) { return sceClibStrncmp(a, b, n); }
char  *strncpy(char *dst, const char *src, size_t n) { return sceClibStrncpy(dst, src, n); }
char  *strchr(const char *s, int c) { return sceClibStrchr(s, c); }
char  *strrchr(const char *s, int c) { return sceClibStrrchr(s, c); }
char  *strstr(const char *h, const char *n) { return sceClibStrstr(h, n); }

int snprintf(char *str, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = sceClibVsnprintf(str, size, fmt, ap);
    va_end(ap);
    return r;
}

int vsnprintf(char *str, size_t size, const char *fmt, va_list ap) {
    return sceClibVsnprintf(str, size, fmt, ap);
}

int printf(const char *fmt, ...) { (void)fmt; return 0; }
int puts(const char *s) { (void)s; return 0; }
int putchar(int c) { return c; }

/* Errno shim (single static slot sufficient for our single worker thread) */
static int g_errno_val = 0;
int *__errno(void) { return &g_errno_val; }

/* Real PS Vita kernel CSPRNG via SceLibKernel (sceKernelGetRandomNumber, max 64B/call) */
int getentropy(void *buf, size_t buflen) {
    if (!buf && buflen > 0) return -1;
    uint8_t *out = (uint8_t *)buf;
    size_t off = 0;
    while (off < buflen) {
        size_t take = (buflen - off > 64) ? 64 : (buflen - off);
        if (sceKernelGetRandomNumber(out + off, (SceSize)take) < 0)
            return -1;
        off += take;
    }
    return 0;
}

int rand(void) {
    unsigned int v = 0;
    getentropy(&v, sizeof(v));
    return (int)(v & 0x7FFFFFFFU);
}

/* Time functions for mbedTLS X.509 validity checks */
time_t time(time_t *tloc) {
    SceDateTime dt;
    time_t t = 0;
    if (sceRtcGetCurrentClockUtc(&dt) >= 0) {
        sceRtcGetTime_t(&dt, &t);
    }
    if (tloc)
        *tloc = t;
    return t;
}

struct tm *gmtime_r(const time_t *timep, struct tm *result) {
    if (!timep || !result)
        return NULL;
    sceClibMemset(result, 0, sizeof(*result));
    SceDateTime dt;
    if (sceRtcSetTime_t(&dt, *timep) >= 0) {
        result->tm_year = dt.year - 1900;
        result->tm_mon  = dt.month - 1;
        result->tm_mday = dt.day;
        result->tm_hour = dt.hour;
        result->tm_min  = dt.minute;
        result->tm_sec  = dt.second;
    }
    return result;
}

int gettimeofday(struct timeval *tv, void *tz) {
    (void)tz;
    if (tv) {
        tv->tv_sec  = (long)time(NULL);
        tv->tv_usec = 0;
    }
    return 0;
}

int clock_gettime(clockid_t clk_id, struct timespec *tp) {
    (void)clk_id;
    if (tp) {
        tp->tv_sec  = time(NULL);
        tp->tv_nsec = 0;
    }
    return 0;
}

/* Real SceKernelLwMutex-backed pthread mutexes (handles 4-byte newlib pthread_mutex_t safely) */
static SceKernelLwMutexWork *get_or_init_mtx(void *m) {
    if (!m) return NULL;
    uintptr_t *slot = (uintptr_t *)m;
    uintptr_t v = *slot;
    /* Newlib PTHREAD_MUTEX_INITIALIZER is 0 or 0xFFFFFFFF */
    if (v == 0 || v == (uintptr_t)-1) {
        SceKernelLwMutexWork *w = (SceKernelLwMutexWork *)sce_paf_malloc(sizeof(SceKernelLwMutexWork));
        if (!w) return NULL;
        sceClibMemset(w, 0, sizeof(*w));
        if (sceKernelCreateLwMutex(w, "vcs_pmtx", 0, 0, NULL) < 0) {
            sce_paf_free(w);
            return NULL;
        }
        if (!__sync_bool_compare_and_swap(slot, v, (uintptr_t)w)) {
            sceKernelDeleteLwMutex(w);
            sce_paf_free(w);
            return (SceKernelLwMutexWork *)(*slot);
        }
        __atomic_add_fetch(&live_mutexes, 1, __ATOMIC_RELAXED);
        return w;
    }
    return (SceKernelLwMutexWork *)v;
}

int pthread_mutex_init(void *m, const void *a) {
    (void)a;
    if (!m) return -1;
    *(uintptr_t *)m = 0;
    return get_or_init_mtx(m) ? 0 : -1;
}

int pthread_mutex_destroy(void *m) {
    if (!m) return 0;
    uintptr_t *slot = (uintptr_t *)m;
    uintptr_t v = *slot;
    if (v != 0 && v != (uintptr_t)-1) {
        SceKernelLwMutexWork *w = (SceKernelLwMutexWork *)v;
        if (sceKernelDeleteLwMutex(w) < 0) return -1;
        __atomic_sub_fetch(&live_mutexes, 1, __ATOMIC_RELAXED);
        sce_paf_free(w);
        *slot = 0;
    }
    return 0;
}

int pthread_mutex_lock(void *m) {
    SceKernelLwMutexWork *w = get_or_init_mtx(m);
    if (!w) return -1;
    return (sceKernelLockLwMutex(w, 1, NULL) >= 0) ? 0 : -1;
}

int pthread_mutex_unlock(void *m) {
    if (!m) return -1;
    uintptr_t v = *(uintptr_t *)m;
    if (v == 0 || v == (uintptr_t)-1) return -1;
    return (sceKernelUnlockLwMutex((SceKernelLwMutexWork *)v, 1) >= 0) ? 0 : -1;
}

/* Minimal qsort (insertion sort - used only for <= 32 history/backup entries) */
void qsort(void *base, size_t nmemb, size_t size, int (*compar)(const void *, const void *)) {
    if (!base || nmemb < 2 || size == 0 || size > 1024)
        return;
    uint8_t *arr = (uint8_t *)base;
    uint8_t tmp[1024];
    for (size_t i = 1; i < nmemb; i++) {
        sceClibMemcpy(tmp, arr + i * size, size);
        size_t j = i;
        while (j > 0 && compar(arr + (j - 1) * size, tmp) > 0) {
            sceClibMemcpy(arr + j * size, arr + (j - 1) * size, size);
            j--;
        }
        sceClibMemcpy(arr + j * size, tmp, size);
    }
}

unsigned long long strtoull(const char *nptr, char **endptr, int base) {
    (void)base;
    const char *p = nptr ? nptr : "";
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    unsigned long long val = 0;
    while (*p >= '0' && *p <= '9') {
        val = val * 10ULL + (unsigned long long)(*p - '0');
        p++;
    }
    if (endptr)
        *endptr = (char *)p;
    return val;
}

/* IPv4 inet_pton for mbedTLS X.509 SAN checks */
int inet_pton(int af, const char *src, void *dst) {
    if (af == 2 /* AF_INET */) {
        return sceNetInetPton(SCE_NET_AF_INET, src, dst);
    }
    return 0;
}

/* Unused stdio/POSIX file stubs pulled in by static libmbedcrypto/libmbedx509 objects */
void  *fopen(const char *p, const char *m) { (void)p; (void)m; return NULL; }
int    fclose(void *f) { (void)f; return 0; }
size_t fread(void *ptr, size_t sz, size_t n, void *f) { (void)ptr; (void)sz; (void)n; (void)f; return 0; }
size_t fwrite(const void *ptr, size_t sz, size_t n, void *f) { (void)ptr; (void)sz; (void)n; (void)f; return 0; }
int    fseek(void *f, long off, int w) { (void)f; (void)off; (void)w; return -1; }
long   ftell(void *f) { (void)f; return -1; }
char  *fgets(char *s, int n, void *f) { (void)s; (void)n; (void)f; return NULL; }
void   setbuf(void *f, char *b) { (void)f; (void)b; }
int    remove(const char *p) { (void)p; return -1; }
int    rename(const char *a, const char *b) { (void)a; (void)b; return -1; }
void  *opendir(const char *n) { (void)n; return NULL; }
void  *readdir(void *d) { (void)d; return NULL; }
int    closedir(void *d) { (void)d; return 0; }
int    stat(const char *p, void *st) { (void)p; (void)st; return -1; }
