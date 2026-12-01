#ifndef DUNLIN_SCHEDULE_CALENDAR_H
#define DUNLIN_SCHEDULE_CALENDAR_H

#include "dunlin/schedule_rule.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DL_SCHEDULE_DAILY, DL_SCHEDULE_WEEKLY, DL_SCHEDULE_CRON
} dl_schedule_calendar_kind;

typedef struct {
    dl_schedule_calendar_kind kind;
    int32_t time_ms;
    uint64_t minutes;
    uint32_t hours, days, months, weekdays;
    int days_or_weekdays;
} dl_schedule_calendar;

typedef enum {
    DL_SCHEDULE_ZONE_OK, DL_SCHEDULE_ZONE_GAP, DL_SCHEDULE_ZONE_ERROR
} dl_schedule_zone_status;

/* Host callbacks for one already opened named zone. Wall milliseconds use a
 * Gregorian local date and clock encoded as if in UTC. Offsets must be less
 * than 24 hours. An overlap resolves to its earlier UTC instant, a gap to
 * ZONE_GAP. Callbacks support one local day outside each UTC endpoint for
 * offset conversion. Context and callbacks are borrowed for synchronous use.
 * Concurrent evaluation requires a thread-safe adapter or separate contexts. */
typedef struct {
    void *context;
    dl_schedule_zone_status (*to_wall)(void *, int64_t utc_ms, int64_t *wall_ms);
    dl_schedule_zone_status (*from_wall)(void *, int64_t wall_ms, int64_t *utc_ms);
} dl_schedule_zone;

/* Parse HH:mm:ss with optional 1-3 decimal digits. ISO weekday mask uses bits
 * 0 (Monday) through 6 (Sunday); daily expects zero. Cron uses exactly five
 * numeric fields, with ranges, steps and lists. Output is caller-owned and
 * assigned only on success. Persist the source rule and named zone separately. */
dl_schedule_status dl_schedule_calendar_clock(dl_schedule_calendar_kind, const char *time,
    unsigned iso_weekdays, dl_schedule_calendar *);
dl_schedule_status dl_schedule_calendar_cron(const char *expression, dl_schedule_calendar *);

/* First strictly future target, or a due decision against a committed target.
 * A backward clock does not admit a future target. The decision never drops a
 * committed target if host timezone data changes. Output is unchanged on error. */
dl_schedule_status dl_schedule_calendar_first(const dl_schedule_calendar *, const dl_schedule_zone *,
    int64_t now_ms, int64_t *target_ms);
dl_schedule_status dl_schedule_calendar_due(const dl_schedule_calendar *, const dl_schedule_zone *,
    int64_t target_ms, int64_t now_ms, dl_schedule_occurrence *);

#ifdef __cplusplus
}
#endif

#endif
