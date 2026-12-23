#ifndef VCS_SESSION_H
#define VCS_SESSION_H

/* All transitions run on the PAF main thread. Closing during LoadAsync
 * defers UnloadAsync until the load callback has returned. */
typedef enum { VCS_IDLE, VCS_LOADING, VCS_VISIBLE, VCS_CLOSING } VcsPhase;
typedef enum { VCS_SHOW, VCS_DEFER, VCS_FOCUS } VcsTap;
typedef struct {
    VcsPhase phase;
    unsigned generation;
    int closing_early;
    int queued;
} VcsSession;

static inline VcsTap vcs_on_tap(VcsSession *s) {
    if (s->phase == VCS_CLOSING || s->closing_early) {
        s->queued = 1;
        return VCS_DEFER;
    }
    if (s->phase != VCS_IDLE) return VCS_FOCUS;
    s->phase = VCS_LOADING;
    ++s->generation;
    return VCS_SHOW;
}
static inline int vcs_on_close(VcsSession *s) {
    if (s->phase == VCS_LOADING) s->closing_early = 1;
    if (s->phase != VCS_VISIBLE) return 0;
    s->phase = VCS_CLOSING;
    return 1;
}
static inline int vcs_on_loaded(VcsSession *s) {
    s->phase = VCS_VISIBLE;
    int close = s->closing_early;
    s->closing_early = 0;
    return close;
}
static inline int vcs_on_unloaded(VcsSession *s) {
    int queued = s->queued;
    s->phase = VCS_IDLE;
    s->closing_early = s->queued = 0;
    return queued;
}
#endif
