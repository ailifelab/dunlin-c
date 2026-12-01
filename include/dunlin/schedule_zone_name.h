#ifndef DUNLIN_SCHEDULE_ZONE_NAME_H
#define DUNLIN_SCHEDULE_ZONE_NAME_H

#ifdef __cplusplus
extern "C" {
#endif

/* Map an exact UTC or case-insensitive Area/Location identifier using the
 * fixed DSH name inventory. Return NULL for unknown or malformed input.
 * The immutable result is borrowed for the life of the process. Thread-safe;
 * it neither reads host data nor guarantees the host has that zone's rules. */
const char *dl_schedule_zone_canonical(const char *name);

#ifdef __cplusplus
}
#endif

#endif
