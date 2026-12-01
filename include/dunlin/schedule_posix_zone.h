#ifndef DUNLIN_SCHEDULE_POSIX_ZONE_H
#define DUNLIN_SCHEDULE_POSIX_ZONE_H

#include "dunlin/schedule_calendar.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dl_schedule_posix_zone dl_schedule_posix_zone;

/* Read a named zone from a trusted, host-supplied zoneinfo directory. Use
 * the installed spelling (UTC or a slash-delimited IANA name). Normal
 * zoneinfo links are supported. Returns NULL for missing, malformed, or
 * unsupported TZif data. The returned immutable handle owns its file data.
 * This POSIX adapter requires a 64-bit time_t and ignores process TZ/TZDIR. */
dl_schedule_posix_zone *dl_schedule_posix_zone_open(const char *root, const char *name);

/* The returned callbacks borrow the handle. They may run concurrently while
 * it stays open. Closing NULL is allowed. */
dl_schedule_zone dl_schedule_posix_zone_callbacks(dl_schedule_posix_zone *);
void dl_schedule_posix_zone_close(dl_schedule_posix_zone *);

/* Strict local date YYYY-MM-DD and time HH:mm:ss[.sss]. Gaps and invalid dates
 * are rejected; a repeated time chooses its earlier instant. The target
 * must be in the supported UTC range and strictly after now_ms. */
dl_schedule_status dl_schedule_local_at(const dl_schedule_zone *, const char *date,
    const char *time, int64_t now_ms, int64_t *target_ms);

#ifdef __cplusplus
}
#endif

#endif
