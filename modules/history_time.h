#ifndef VCS_HISTORY_TIME_H
#define VCS_HISTORY_TIME_H
#include <psp2/rtc.h>
#include <time.h>
#include <stdio.h>
#include "cloud_save.h"

/* The list and the selection dialog must refer to the same local time. */
static inline void vcs_history_time(const VcsSnapshot *item,char *out,size_t cap) {
    SceDateTime dt;
    SceRtcTick utc,local;
    if (item->modified && (time_t)item->modified>0 &&
        sceRtcSetTime_t(&dt,(time_t)item->modified)>=0 && sceRtcGetTick(&dt,&utc)>=0 &&
        sceRtcConvertUtcToLocalTime(&utc,&local)>=0 && sceRtcSetTick(&dt,&local)>=0) {
        snprintf(out,cap,"%04d/%02d/%02d %02d:%02d:%02d",
                 dt.year,dt.month,dt.day,dt.hour,dt.minute,dt.second);
    } else {
        snprintf(out,cap,"%.15s (时区未知)",item->filename);
    }
}
#endif
