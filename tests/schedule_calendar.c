#define _DEFAULT_SOURCE
#include "dunlin/schedule_calendar.h"
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static dl_schedule_zone_status to_wall(void *unused, int64_t utc, int64_t *wall)
{
    (void)unused;
    time_t seconds = (time_t)(utc / 1000 - (utc % 1000 < 0));
    struct tm local;
    if (!localtime_r(&seconds, &local)) return DL_SCHEDULE_ZONE_ERROR;
    *wall = (int64_t)timegm(&local) * 1000 + (utc - (int64_t)seconds * 1000);
    return DL_SCHEDULE_ZONE_OK;
}

/* Fixture only. Use the platform's named TZ for this single-threaded host.
 * Probe both DST settings and confirm exact wall-clock round trips. */
static dl_schedule_zone_status from_wall(void *unused, int64_t wall, int64_t *utc)
{
    (void)unused;
    time_t seconds = (time_t)(wall / 1000 - (wall % 1000 < 0));
    struct tm local;
    if (!gmtime_r(&seconds, &local)) return DL_SCHEDULE_ZONE_ERROR;
    int found = 0;
    int64_t earlier = 0;
    for (int mode = -1; mode <= 1; ++mode) {
        struct tm guess = local;
        guess.tm_isdst = mode;
        int64_t candidate = (int64_t)mktime(&guess) * 1000 + (wall - (int64_t)seconds * 1000);
        int64_t round_trip = 0;
        if (to_wall(NULL, candidate, &round_trip) != DL_SCHEDULE_ZONE_OK)
            return DL_SCHEDULE_ZONE_ERROR;
        if (round_trip == wall && (!found || candidate < earlier)) {
            found = 1;
            earlier = candidate;
        }
    }
    if (!found) return DL_SCHEDULE_ZONE_GAP;
    *utc = earlier;
    return DL_SCHEDULE_ZONE_OK;
}

static dl_schedule_zone_status corrupt_zone(void *unused, int64_t wall, int64_t *utc)
{
    (void)unused;
    (void)wall;
    *utc = INT64_MAX;
    return DL_SCHEDULE_ZONE_OK;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    dl_schedule_zone zone = {.to_wall = to_wall, .from_wall = from_wall};
    dl_schedule_calendar simple;
    assert(dl_schedule_calendar_clock(DL_SCHEDULE_DAILY, "12:00:00", 0, &simple) == DL_SCHEDULE_OK);
    assert(!setenv("TZ", "UTC", 1));
    tzset();
    int64_t untouched = -42;
    zone.from_wall = corrupt_zone;
    assert(dl_schedule_calendar_first(&simple, &zone, 0, &untouched) == DL_SCHEDULE_INVALID);
    assert(untouched == -42);
    zone.from_wall = from_wall;

    FILE *input = fopen(argv[1], "r");
    assert(input != NULL);
    unsigned count = 0;
    char line[512];
    while (fgets(line, sizeof line, input)) {
        if (line[0] == '#') continue;
        char id[80], op[10], kind[10], name[80], expression[160];
        int64_t now, target;
        unsigned days;
        assert(sscanf(line, "%79s %9s %9s %79s %" SCNd64 " %" SCNd64 " %u %159[^\n]",
                    id, op, kind, name, &now, &target, &days, expression) == 8);
        const char *tzdir = getenv("TZDIR");
        char filename[512];
        int length = snprintf(filename, sizeof filename, "%s/%s",
                              tzdir ? tzdir : "/usr/share/zoneinfo", name);
        assert(length > 0 && (size_t)length < sizeof filename && !access(filename, R_OK));
        assert(!setenv("TZ", name, 1));
        tzset();
        dl_schedule_calendar rule = {.kind = DL_SCHEDULE_DAILY, .time_ms = -1};
        dl_schedule_status status = !strcmp(kind, "cron")
          ? dl_schedule_calendar_cron(expression, &rule)
          : dl_schedule_calendar_clock(!strcmp(kind, "daily") ? DL_SCHEDULE_DAILY : DL_SCHEDULE_WEEKLY,
                                      expression, days, &rule);
        dl_schedule_occurrence result = {.occurrence_ms = -42, .next_ms = -42, .has_next = 0};
        if (status == DL_SCHEDULE_OK) {
            if (!strcmp(op, "first"))
                status = dl_schedule_calendar_first(&rule, &zone, now, &result.occurrence_ms);
            else
                status = dl_schedule_calendar_due(&rule, &zone, target, now, &result);
        } else {
            assert(rule.kind == DL_SCHEDULE_DAILY && rule.time_ms == -1);
        }
        printf("{\"id\":\"%s\",\"accepted\":%s", id, status == DL_SCHEDULE_OK ? "true" : "false");
        if (status == DL_SCHEDULE_OK) {
            printf(",\"occurrenceMs\":%" PRId64, result.occurrence_ms);
            if (result.has_next) printf(",\"nextMs\":%" PRId64, result.next_ms);
        } else {
            assert(result.occurrence_ms == -42 && result.next_ms == -42 && !result.has_next);
        }
        puts("}");
        ++count;
    }
    assert(count && !ferror(input));
    fclose(input);
}
