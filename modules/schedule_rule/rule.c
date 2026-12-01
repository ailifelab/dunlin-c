#include "dunlin/schedule_rule.h"

static int valid_instant(int64_t value)
{
    return value>=DL_SCHEDULE_MIN_MS&&value<=DL_SCHEDULE_MAX_MS;
}

dl_schedule_status dl_schedule_first(dl_schedule_kind kind,int64_t timing,int64_t now_ms,
                                     int64_t *target_ms)
{
    if(!target_ms||kind<DL_SCHEDULE_AFTER||kind>DL_SCHEDULE_EVERY||!valid_instant(now_ms))
        return DL_SCHEDULE_INVALID;
    if(kind==DL_SCHEDULE_AT){
        if(!valid_instant(timing))return DL_SCHEDULE_OUT_OF_RANGE;
        if(timing<=now_ms)return DL_SCHEDULE_INVALID;
        *target_ms=timing;
        return DL_SCHEDULE_OK;
    }
    const int64_t minimum=kind==DL_SCHEDULE_EVERY?DL_SCHEDULE_MIN_RATE_SECONDS:1;
    if(timing<minimum)return DL_SCHEDULE_INVALID;
    if(timing>(DL_SCHEDULE_MAX_MS-now_ms)/1000)return DL_SCHEDULE_OUT_OF_RANGE;
    *target_ms=now_ms+timing*1000;
    return DL_SCHEDULE_OK;
}

dl_schedule_status dl_schedule_due(dl_schedule_kind kind,int64_t interval_seconds,int64_t target_ms,
                                   int64_t now_ms,dl_schedule_occurrence *out)
{
    if(!out||kind<DL_SCHEDULE_AFTER||kind>DL_SCHEDULE_EVERY||
       !valid_instant(target_ms)||!valid_instant(now_ms)||
       (kind==DL_SCHEDULE_EVERY?interval_seconds<DL_SCHEDULE_MIN_RATE_SECONDS:interval_seconds!=0))
        return DL_SCHEDULE_INVALID;
    if(now_ms<target_ms)return DL_SCHEDULE_NOT_DUE;
    dl_schedule_occurrence result={.occurrence_ms=target_ms};
    /* A period larger than the entire representable timeline can have no
     * later occurrence. Avoid converting such a duration to milliseconds. */
    if(kind==DL_SCHEDULE_EVERY){
        if(interval_seconds>INT64_C(9007199254740991)/1000)return DL_SCHEDULE_OUT_OF_RANGE;
        if(interval_seconds<=(DL_SCHEDULE_MAX_MS-target_ms)/1000){
            int64_t interval=interval_seconds*1000;
            result.occurrence_ms=now_ms-(now_ms-target_ms)%interval;
            if(interval<=DL_SCHEDULE_MAX_MS-result.occurrence_ms){
                result.next_ms=result.occurrence_ms+interval;
                result.has_next=1;
            }
        }
    }
    *out=result;
    return DL_SCHEDULE_OK;
}
