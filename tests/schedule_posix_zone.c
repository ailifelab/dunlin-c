#include "dunlin/schedule_posix_zone.h"
#include <assert.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    dl_schedule_zone zone;
    int64_t expected_wall;
} parallel_case;

static void *observe_zone(void *user)
{
    parallel_case *check = user;
    for (int i = 0; i < 1000; ++i) {
        const int64_t utc = INT64_C(1782907200123);
        int64_t wall = -1, inverse = -1;
        assert(check->zone.to_wall(check->zone.context, utc, &wall) == DL_SCHEDULE_ZONE_OK);
        assert(wall == check->expected_wall);
        assert(check->zone.from_wall(check->zone.context, wall, &inverse) == DL_SCHEDULE_ZONE_OK);
        assert(inverse == utc);
    }
    return NULL;
}

static void check_zone_files(const char *root, const char *broken)
{
    const char *const invalid[] = {"", "GMT+4", "/etc/localtime", "America/No_Such_City",
        "America/../UTC", "America/./New_York", "America//New_York", "right/UTC"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        assert(!dl_schedule_posix_zone_open(root, invalid[i]));
    assert(!dl_schedule_posix_zone_open(broken, "UTC"));
    assert(!dl_schedule_posix_zone_open(broken, "Test/Bad_Count"));
    assert(!dl_schedule_posix_zone_open(broken, "Test/Blocked_FIFO"));
    dl_schedule_posix_zone *utc = dl_schedule_posix_zone_open(root, "UTC");
    dl_schedule_posix_zone *ny = dl_schedule_posix_zone_open(root, "America/New_York");
    assert(utc && ny);
    parallel_case one = {dl_schedule_posix_zone_callbacks(utc), INT64_C(1782907200123)};
    parallel_case two = {dl_schedule_posix_zone_callbacks(ny), INT64_C(1782892800123)};
    pthread_t threads[2];
    assert(!pthread_create(&threads[0], NULL, observe_zone, &one));
    assert(!pthread_create(&threads[1], NULL, observe_zone, &two));
    assert(!pthread_join(threads[0], NULL) && !pthread_join(threads[1], NULL));
    dl_schedule_posix_zone_close(utc);
    dl_schedule_posix_zone_close(ny);
}

static dl_schedule_status recurring(const char *kind, const char *op, const char *expression,
    unsigned days, const dl_schedule_zone *zone, int64_t now, int64_t target, dl_schedule_occurrence *out)
{
    dl_schedule_calendar rule;
    dl_schedule_status status = !strcmp(kind, "cron")
        ? dl_schedule_calendar_cron(expression, &rule)
        : dl_schedule_calendar_clock(!strcmp(kind, "daily") ? DL_SCHEDULE_DAILY : DL_SCHEDULE_WEEKLY,
                                     expression, days, &rule);
    if (status != DL_SCHEDULE_OK) return status;
    if (!strcmp(op, "first"))
        return dl_schedule_calendar_first(&rule, zone, now, &out->occurrence_ms);
    assert(!strcmp(op, "due"));
    return dl_schedule_calendar_due(&rule, zone, target, now, out);
}

static void trace(const char *root, const char *fixture)
{
    FILE *file = fopen(fixture, "r");
    assert(file);
    char line[512];
    while (fgets(line, sizeof line, file)) {
        if (line[0] == '#') continue;
        char id[80], op[10], kind[10], name[80], selector[160];
        unsigned days;
        int64_t now, target;
        assert(sscanf(line, "%79s %9s %9s %79s %" SCNd64 " %" SCNd64 " %u %159[^\n]",
                      id, op, kind, name, &now, &target, &days, selector) == 8);
        dl_schedule_posix_zone *owned = dl_schedule_posix_zone_open(root, name);
        dl_schedule_zone zone = dl_schedule_posix_zone_callbacks(owned);
        dl_schedule_occurrence output = {.occurrence_ms = -42, .next_ms = -42};
        dl_schedule_status status = DL_SCHEDULE_INVALID;
        if (owned && !strcmp(kind, "local-at")) {
            char date[20], time[32];
            assert(sscanf(selector, "%19s %31s", date, time) == 2);
            status = dl_schedule_local_at(&zone, date, time, now, &output.occurrence_ms);
        } else if (owned) {
            status = recurring(kind, op, selector, days, &zone, now, target, &output);
        }
        printf("{\"id\":\"%s\",\"accepted\":%s", id, status == DL_SCHEDULE_OK ? "true" : "false");
        if (status == DL_SCHEDULE_OK) {
            printf(",\"occurrenceMs\":%" PRId64, output.occurrence_ms);
            if (output.has_next) printf(",\"nextMs\":%" PRId64, output.next_ms);
        } else {
            assert(output.occurrence_ms == -42 && output.next_ms == -42);
        }
        puts("}");
        dl_schedule_posix_zone_close(owned);
    }
    assert(!ferror(file));
    fclose(file);
}

int main(int argc, char **argv)
{
    assert(argc == 5);
    check_zone_files(argv[1], argv[2]);
    trace(argv[1], argv[3]);
    trace(argv[1], argv[4]);
}
