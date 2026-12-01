#ifndef DUNLIN_SCHEDULE_RULE_H
#define DUNLIN_SCHEDULE_RULE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* UTC milliseconds for years 0001 through 9999, inclusive. */
#define DL_SCHEDULE_MIN_MS (-INT64_C(62135596800000))
#define DL_SCHEDULE_MAX_MS INT64_C(253402300799999)
#define DL_SCHEDULE_MIN_RATE_SECONDS INT64_C(60)

typedef enum {
    DL_SCHEDULE_AFTER, DL_SCHEDULE_AT, DL_SCHEDULE_EVERY
} dl_schedule_kind;

typedef enum {
    DL_SCHEDULE_OK, DL_SCHEDULE_INVALID, DL_SCHEDULE_NOT_DUE, DL_SCHEDULE_OUT_OF_RANGE
} dl_schedule_status;

typedef struct {
    int64_t occurrence_ms;
    int64_t next_ms;
    int has_next;
} dl_schedule_occurrence;

/* For AT, timing is a resolved UTC instant. For AFTER and EVERY it is a delay
 * in seconds. The host supplies the wall-clock sample and resolves local time.
 * Return the first strictly future target. No allocation or shared state. All
 * output arguments are caller-owned and assigned only on success. */
dl_schedule_status dl_schedule_first(dl_schedule_kind, int64_t timing, int64_t now_ms,
    int64_t *target_ms);

/* Resolve an already stored target. Only EVERY uses interval_seconds. The
 * latest due occurrence and first strictly future target are computed without
 * enumerating missed ticks. Check has_next before using next_ms. No allocation
 * or shared state. The caller owns out, which is unchanged on error. */
dl_schedule_status dl_schedule_due(dl_schedule_kind, int64_t interval_seconds,
    int64_t target_ms, int64_t now_ms, dl_schedule_occurrence *out);

#ifdef __cplusplus
}
#endif

#endif
