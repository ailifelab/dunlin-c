#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "dunlin/schedule_posix_zone.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ZONE_DAY 86400
#define ZONE_FILE_LIMIT (1024 * 1024)

typedef struct {
    int mode, month, week, day, second;
    char clock;
} transition_rule;

typedef struct {
    int present, seasonal, standard, daylight;
    transition_rule start, end;
} future_rule;

struct dl_schedule_posix_zone {
    size_t transition_count, type_count, width;
    unsigned char *data;
    const unsigned char *transitions, *indices, *types, *labels;
    future_rule future;
    int offsets[258];
    size_t offset_count;
};

static int alpha(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int digit(char c) { return c >= '0' && c <= '9'; }

static int zone_name(const char *name)
{
    if (!name || !alpha(*name)) return 0;
    if (!strcmp(name, "UTC")) return 1;
    size_t length = strlen(name);
    if (length > 255 || !strchr(name, '/')) return 0;
    if (!strncmp(name, "right/", 6) || !strncmp(name, "posix/", 6)) return 0;
    const char *part = name;
    for (const char *p = name; ; ++p) {
        if (!*p || *p == '/') {
            size_t component = (size_t)(p - part);
            if (!component || (component == 1 && part[0] == '.') ||
                (component == 2 && part[0] == '.' && part[1] == '.')) return 0;
            if (!*p) return 1;
            part = p + 1;
        } else if (!alpha(*p) && !digit(*p) && *p != '_' && *p != '+' && *p != '-') {
            if (*p != '.') return 0;
        }
    }
}

static uint64_t big_endian(const unsigned char *data, size_t width)
{
    uint64_t n = 0;
    for (size_t i = 0; i < width; ++i) n = (n << 8) | data[i];
    return n;
}

static int64_t signed_field(const unsigned char *data, size_t width)
{
    uint64_t n = big_endian(data, width);
    if (!(data[0] & 128u)) return (int64_t)n;
    uint64_t mask = width == 4 ? UINT32_MAX : UINT64_MAX;
    return -1 - (int64_t)(mask ^ n);
}

static int number(const char **p, unsigned maximum, int *out)
{
    if (!digit(**p)) return 0;
    unsigned n = 0;
    do {
        n = 10 * n + (unsigned)(*(*p)++ - '0');
        if (n > maximum) return 0;
    } while (digit(**p));
    *out = (int)n;
    return 1;
}

static int clock_seconds(const char **p, int max_hour, int *out)
{
    int sign = 1, hour, minute = 0, second = 0;
    if (**p == '+' || **p == '-') sign = *(*p)++ == '-' ? -1 : 1;
    if (!number(p, (unsigned)max_hour, &hour)) return 0;
    if (**p == ':') {
        ++*p;
        if (!number(p, 59, &minute)) return 0;
        if (**p == ':') {
            ++*p;
            if (!number(p, 59, &second)) return 0;
        }
    }
    *out = sign * ((hour * 60 + minute) * 60 + second);
    return 1;
}

static int abbreviation(const char **p)
{
    if (**p == '<') {
        const char *begin = ++*p;
        while (alpha(**p) || digit(**p) || **p == '+' || **p == '-') ++*p;
        if (*p - begin < 3 || **p != '>') return 0;
        ++*p;
        return 1;
    }
    const char *begin = *p;
    while (alpha(**p)) ++*p;
    return *p - begin >= 3;
}

static int rule_date(const char **p, transition_rule *rule)
{
    rule->mode = 'N';
    rule->second = 7200;
    rule->clock = 'w';
    if (**p == 'M') {
        rule->mode = *(*p)++;
        if (!number(p, 12, &rule->month) || rule->month == 0 || *(*p)++ != '.' ||
            !number(p, 5, &rule->week) || rule->week == 0 || *(*p)++ != '.' ||
            !number(p, 6, &rule->day)) return 0;
    } else if (**p == 'J') {
        rule->mode = *(*p)++;
        if (!number(p, 365, &rule->day) || !rule->day) return 0;
    } else if (!number(p, 365, &rule->day)) return 0;
    if (**p == '/') {
        ++*p;
        if (!clock_seconds(p, 167, &rule->second)) return 0;
        if (**p && strchr("wsugz", **p)) rule->clock = *(*p)++;
    }
    return 1;
}

static int valid_offset(int64_t value) { return value > -ZONE_DAY && value < ZONE_DAY; }

static int read_footer(unsigned char *data, size_t size, future_rule *rule)
{
    if (size < 2 || data[0] != '\n' || data[size - 1] != '\n') return 0;
    if (size == 2) return 1;
    if (memchr(data + 1, 0, size - 2)) return 0;
    data[size - 1] = 0;
    const char *p = (const char *)data + 1;
    if (!abbreviation(&p) || !clock_seconds(&p, 23, &rule->standard)) return 0;
    rule->standard = -rule->standard;
    rule->present = 1;
    if (!*p) return 1;
    if (!abbreviation(&p)) return 0;
    rule->daylight = rule->standard + 3600;
    if (*p != ',') {
        if (!clock_seconds(&p, 23, &rule->daylight)) return 0;
        rule->daylight = -rule->daylight;
    }
    rule->seasonal = 1;
    return valid_offset(rule->daylight) && *p++ == ',' && rule_date(&p, &rule->start) &&
           *p++ == ',' && rule_date(&p, &rule->end) && !*p;
}

/* Header counters are validated before any indexes into the data block. */
static size_t read_block(dl_schedule_posix_zone *zone, const unsigned char *data,
    size_t available, size_t width)
{
    if (available < 44 || memcmp(data, "TZif", 4)) return 0;
    uint64_t ut = big_endian(data + 20, 4), wall = big_endian(data + 24, 4);
    uint64_t leap = big_endian(data + 28, 4), times = big_endian(data + 32, 4);
    uint64_t types = big_endian(data + 36, 4), labels = big_endian(data + 40, 4);
    if (leap || !types || types > 256 || !labels || (ut && ut != types) ||
        (wall && wall != types)) return 0;
    uint64_t total = 44 + (width + 1) * times + 6 * types + labels + wall + ut;
    if (total > available) return 0;
    zone->transition_count = (size_t)times;
    zone->type_count = (size_t)types;
    zone->width = width;
    zone->transitions = data + 44;
    zone->indices = zone->transitions + width * times;
    zone->types = zone->indices + times;
    zone->labels = zone->types + 6 * types;
    for (size_t i = 0; i < types; ++i) {
        const unsigned char *type = zone->types + 6 * i;
        if (!valid_offset(signed_field(type, 4)) || type[4] > 1 || type[5] >= labels ||
            !memchr(zone->labels + type[5], 0, (size_t)labels - type[5])) return 0;
    }
    for (size_t i = 0; i < times; ++i) {
        const unsigned char *t = zone->transitions + i * width;
        if (zone->indices[i] >= types ||
            (i && signed_field(t, width) <= signed_field(t - width, width))) return 0;
    }
    return (size_t)total;
}

static int read_zone(dl_schedule_posix_zone *zone, size_t size)
{
    size_t next = read_block(zone, zone->data, size, 4);
    if (!next) return 0;
    unsigned char version = zone->data[4];
    if (!version) return next == size;
    if (version < '2' || version > '4' || size - next < 44 ||
        zone->data[next + 4] != version) return 0;
    size_t block = read_block(zone, zone->data + next, size - next, 8);
    if (!block) return 0;
    return read_footer(zone->data + next + block, size - next - block, &zone->future);
}

static void add_offset(dl_schedule_posix_zone *zone, int offset)
{
    for (size_t i = 0; i < zone->offset_count; ++i)
        if (zone->offsets[i] == offset) return;
    zone->offsets[zone->offset_count++] = offset;
}

void dl_schedule_posix_zone_close(dl_schedule_posix_zone *zone)
{
    if (!zone) return;
    free(zone->data);
    free(zone);
}

dl_schedule_posix_zone *dl_schedule_posix_zone_open(const char *root, const char *name)
{
    if (!root || !zone_name(name) || sizeof(time_t) < 8) return NULL;
    int directory = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) return NULL;
    int file = openat(directory, name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    close(directory);
    if (file < 0) return NULL;
    struct stat statbuf;
    int ok = !fstat(file, &statbuf) && S_ISREG(statbuf.st_mode) &&
             statbuf.st_size >= 44 && statbuf.st_size <= ZONE_FILE_LIMIT;
    dl_schedule_posix_zone *zone = ok ? calloc(1, sizeof(*zone)) : NULL;
    size_t length = zone ? (size_t)statbuf.st_size : 0;
    if (zone) zone->data = malloc(length);
    size_t filled = 0;
    while (zone && zone->data && filled < length) {
        ssize_t got = read(file, zone->data + filled, length - filled);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        filled += (size_t)got;
    }
    close(file);
    if (zone && filled == length && read_zone(zone, length)) {
        for (size_t i = 0; i < zone->type_count; ++i)
            add_offset(zone, (int)signed_field(zone->types + i * 6, 4));
        if (zone->future.present) add_offset(zone, zone->future.standard);
        if (zone->future.seasonal) add_offset(zone, zone->future.daylight);
        return zone;
    }
    dl_schedule_posix_zone_close(zone);
    return NULL;
}

static int64_t transition(const transition_rule *rule, int year, int prior, int standard)
{
    struct tm date = {.tm_year = year - 1900, .tm_mday = 1};
    int days = rule->day;
    if (rule->mode == 'M') {
        date.tm_mon = rule->month - 1;
        struct tm first = date;
        timegm(&first);
        days = (rule->day - first.tm_wday + 7) % 7 + (rule->week - 1) * 7;
        struct tm probe = date;
        probe.tm_mday += days;
        timegm(&probe);
        if (probe.tm_mon != date.tm_mon) days -= 7;
    } else if (rule->mode == 'J') {
        --days;
        int leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
        if (leap && days >= 59) ++days;
    }
    int adjustment = rule->clock == 'w' ? prior : rule->clock == 's' ? standard : 0;
    return (int64_t)timegm(&date) + (int64_t)days * ZONE_DAY + rule->second - adjustment;
}

static int future_offset(const future_rule *future, int64_t seconds, int *offset)
{
    *offset = future->standard;
    if (!future->seasonal) return 1;
    time_t utc = (time_t)seconds;
    struct tm date;
    if (!gmtime_r(&utc, &date)) return 0;
    int year = date.tm_year + 1900;
    int64_t latest = INT64_MIN;
    for (int y = year - 1; y <= year + 1; ++y) {
        int64_t start = transition(&future->start, y, future->standard, future->standard);
        int64_t end = transition(&future->end, y, future->daylight, future->standard);
        if (start > latest && start <= seconds) { latest = start; *offset = future->daylight; }
        if (end > latest && end <= seconds) { latest = end; *offset = future->standard; }
    }
    return 1;
}

static int offset_at(const dl_schedule_posix_zone *zone, int64_t milliseconds, int *offset)
{
    int64_t seconds = milliseconds / 1000 - (milliseconds % 1000 < 0);
    size_t low = 0, high = zone->transition_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        int64_t instant = signed_field(zone->transitions + middle * zone->width, zone->width);
        if (instant <= seconds) low = middle + 1;
        else high = middle;
    }
    if (low == zone->transition_count) {
        if (zone->future.present) return future_offset(&zone->future, seconds, offset);
        if (low && seconds > signed_field(zone->transitions + (low - 1) * zone->width, zone->width))
            return 0;
    }
    const unsigned char *type = zone->types + (low ? zone->indices[low - 1] * 6u : 0);
    if (!strcmp((const char *)zone->labels + type[5], "-00")) return 0;
    *offset = (int)signed_field(type, 4);
    return 1;
}

static int safe_range(int64_t ms)
{
    const int64_t padding = 2 * INT64_C(86400000);
    return ms >= DL_SCHEDULE_MIN_MS - padding && ms <= DL_SCHEDULE_MAX_MS + padding;
}

static dl_schedule_zone_status utc_to_wall(void *context, int64_t utc, int64_t *wall)
{
    int offset;
    if (!context || !wall || !safe_range(utc) || !offset_at(context, utc, &offset))
        return DL_SCHEDULE_ZONE_ERROR;
    *wall = utc + (int64_t)offset * 1000;
    return DL_SCHEDULE_ZONE_OK;
}

static dl_schedule_zone_status wall_to_utc(void *context, int64_t wall, int64_t *utc)
{
    const dl_schedule_posix_zone *zone = context;
    if (!zone || !utc || !safe_range(wall)) return DL_SCHEDULE_ZONE_ERROR;
    int unknown = 0;
    int64_t best = INT64_MAX;
    for (size_t i = 0; i < zone->offset_count; ++i) {
        int guess = zone->offsets[i];
        int64_t candidate = wall - (int64_t)guess * 1000;
        int actual;
        if (!offset_at(zone, candidate, &actual)) { unknown = 1; continue; }
        if (guess == actual && candidate < best) best = candidate;
    }
    if (best == INT64_MAX) return unknown ? DL_SCHEDULE_ZONE_ERROR : DL_SCHEDULE_ZONE_GAP;
    *utc = best;
    return DL_SCHEDULE_ZONE_OK;
}

dl_schedule_zone dl_schedule_posix_zone_callbacks(dl_schedule_posix_zone *zone)
{
    return (dl_schedule_zone){zone, utc_to_wall, wall_to_utc};
}

dl_schedule_status dl_schedule_local_at(const dl_schedule_zone *zone, const char *date,
    const char *time, int64_t now_ms, int64_t *target_ms)
{
    if (!zone || !zone->from_wall || !target_ms || !date || strlen(date) != 10 ||
        date[4] != '-' || date[7] != '-') return DL_SCHEDULE_INVALID;
    unsigned year = 0, month = 0, day = 0;
    for (unsigned i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) continue;
        if (!digit(date[i])) return DL_SCHEDULE_INVALID;
        unsigned *part = i < 4 ? &year : i < 7 ? &month : &day;
        *part = *part * 10 + (unsigned)(date[i] - '0');
    }
    dl_schedule_calendar clock;
    if (!year || month < 1 || month > 12 || day < 1 || day > 31 ||
        dl_schedule_calendar_clock(DL_SCHEDULE_DAILY, time, 0, &clock) != DL_SCHEDULE_OK)
        return DL_SCHEDULE_INVALID;
    struct tm inputs = {.tm_year = (int)year - 1900, .tm_mon = (int)month - 1, .tm_mday = (int)day};
    time_t midnight = timegm(&inputs);
    if (inputs.tm_mday != (int)day || inputs.tm_mon != (int)month - 1 ||
        inputs.tm_year != (int)year - 1900 || sizeof(time_t) < 8) return DL_SCHEDULE_INVALID;
    int64_t wall = (int64_t)midnight * 1000 + clock.time_ms, utc = 0;
    if (zone->from_wall(zone->context, wall, &utc) != DL_SCHEDULE_ZONE_OK ||
        utc <= wall - INT64_C(86400000) || utc >= wall + INT64_C(86400000)) return DL_SCHEDULE_INVALID;
    return dl_schedule_first(DL_SCHEDULE_AT, utc, now_ms, target_ms);
}
