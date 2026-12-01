#include "dunlin/schedule_calendar.h"

#define MINUTE_MS 60000
#define DAY_MS INT64_C(86400000)
#define GREGORIAN_CYCLE 146097

static int digit(char c) { return c >= '0' && c <= '9'; }

static int separator(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

static int64_t day_of(int64_t ms)
{
    return ms / DAY_MS - (ms % DAY_MS < 0);
}

static int instant(int64_t ms)
{
    return ms >= DL_SCHEDULE_MIN_MS && ms <= DL_SCHEDULE_MAX_MS;
}

static int weekday(int64_t day)
{
    int w = (int)((day + 4) % 7);
    return w < 0 ? w + 7 : w;
}

/* Decompose days since 1970 into March-based Gregorian cycles. */
static void month_day(int64_t day, unsigned *month, unsigned *date)
{
    int64_t shifted = day + 719468;
    int64_t era = (shifted < 0 ? shifted - (GREGORIAN_CYCLE - 1) : shifted) / GREGORIAN_CYCLE;
    unsigned elapsed = (unsigned)(shifted - era * GREGORIAN_CYCLE);
    unsigned year = (elapsed - elapsed / 1460 + elapsed / 36524 - elapsed / 146096) / 365;
    unsigned yday = elapsed - (365 * year + year / 4 - year / 100);
    unsigned index = (5 * yday + 2) / 153;
    *month = index < 10 ? index + 3 : index - 9;
    *date = yday - (153 * index + 2) / 5 + 1;
}

static int two_digits(const char **input, int maximum)
{
    const char *p = *input;
    if (!digit(p[0]) || !digit(p[1])) return -1;
    int value = 10 * (p[0] - '0') + p[1] - '0';
    if (value > maximum) return -1;
    *input += 2;
    return value;
}

dl_schedule_status dl_schedule_calendar_clock(dl_schedule_calendar_kind kind, const char *time,
    unsigned weekdays, dl_schedule_calendar *out)
{
    if (!time || !out || (kind != DL_SCHEDULE_DAILY && kind != DL_SCHEDULE_WEEKLY) ||
        (kind == DL_SCHEDULE_DAILY ? weekdays != 0 : weekdays == 0 || weekdays > 127))
        return DL_SCHEDULE_INVALID;
    int hour = two_digits(&time, 23);
    if (hour < 0 || *time++ != ':') return DL_SCHEDULE_INVALID;
    int minute = two_digits(&time, 59);
    if (minute < 0 || *time++ != ':') return DL_SCHEDULE_INVALID;
    int second = two_digits(&time, 59);
    if (second < 0) return DL_SCHEDULE_INVALID;
    int fraction = 0;
    if (*time == '.') {
        ++time;
        if (!digit(*time)) return DL_SCHEDULE_INVALID;
        for (int factor = 100; factor && digit(*time); factor /= 10)
            fraction += factor * (*time++ - '0');
    }
    if (*time) return DL_SCHEDULE_INVALID;
    dl_schedule_calendar rule = {.kind = kind, .time_ms = ((hour * 60 + minute) * 60 + second) * 1000 + fraction,
                                 .weekdays = (weekdays << 1 & 127u) | (weekdays >> 6)};
    *out = rule;
    return DL_SCHEDULE_OK;
}

static uint64_t decimal(const char **input)
{
    const uint64_t limit = UINT64_C(9007199254740991);
    uint64_t n = 0;
    if (!digit(**input)) return UINT64_MAX;
    do {
        unsigned value = (unsigned)(*(*input)++ - '0');
        if (n > (limit - value) / 10) return UINT64_MAX;
        n = 10 * n + value;
    } while (digit(**input));
    return n;
}

static uint64_t cron_field(const char **input, unsigned minimum, unsigned maximum)
{
    uint64_t mask = 0;
    do {
        int range = 0;
        uint64_t first, last;
        if (**input == '*') {
            ++*input;
            first = minimum;
            last = maximum;
            range = 1;
        } else {
            first = last = decimal(input);
            if (**input == '-') {
                ++*input;
                last = decimal(input);
                range = 1;
            }
        }
        if (first < minimum || last > maximum || first > last) return 0;
        uint64_t step = 1;
        if (**input == '/') {
            ++*input;
            step = decimal(input);
            if (!range || step == 0 || step == UINT64_MAX) return 0;
        }
        for (uint64_t n = first; n <= last; n += step) mask |= UINT64_C(1) << n;
        if (**input != ',') break;
        ++*input;
    } while (1);
    return mask;
}

dl_schedule_status dl_schedule_calendar_cron(const char *text, dl_schedule_calendar *out)
{
    if (!text || !out) return DL_SCHEDULE_INVALID;
    static const unsigned minimum[] = {0, 0, 1, 1, 0};
    static const unsigned maximum[] = {59, 23, 31, 12, 7};
    uint64_t values[5];
    int star_day = 0, star_weekday = 0;
    for (unsigned field = 0; field < 5; ++field) {
        if (field == 2) star_day = *text == '*';
        if (field == 4) star_weekday = *text == '*';
        values[field] = cron_field(&text, minimum[field], maximum[field]);
        if (!values[field]) return DL_SCHEDULE_INVALID;
        if (field < 4) {
            if (!separator(*text)) return DL_SCHEDULE_INVALID;
            do { ++text; } while (separator(*text));
        }
    }
    if (*text) return DL_SCHEDULE_INVALID;
    *out = (dl_schedule_calendar){.kind = DL_SCHEDULE_CRON, .minutes = values[0],
       .hours = (uint32_t)values[1], .days = (uint32_t)values[2], .months = (uint32_t)values[3],
       .weekdays = (uint32_t)((values[4] & 127u) | (values[4] >> 7)),
       .days_or_weekdays = !star_day && !star_weekday};
    return DL_SCHEDULE_OK;
}

static int valid(const dl_schedule_calendar *rule, const dl_schedule_zone *zone)
{
    if (!rule || !zone || !zone->to_wall || !zone->from_wall || rule->weekdays > 127)
        return 0;
    switch (rule->kind) {
    case DL_SCHEDULE_DAILY:
    case DL_SCHEDULE_WEEKLY:
        return rule->time_ms >= 0 && rule->time_ms < DAY_MS &&
               (rule->weekdays != 0) == (rule->kind == DL_SCHEDULE_WEEKLY);
    case DL_SCHEDULE_CRON:
        return rule->minutes && !(rule->minutes >> 60) &&
               rule->hours && !(rule->hours >> 24) &&
               rule->days && !(rule->days & 1) &&
               rule->months && !(rule->months & ~8190u) && rule->weekdays;
    }
    return 0;
}

static int dates_match(const dl_schedule_calendar *rule, int64_t day)
{
    if (rule->kind == DL_SCHEDULE_DAILY) return 1;
    const int week = (rule->weekdays >> weekday(day)) & 1;
    if (rule->kind == DL_SCHEDULE_WEEKLY) return week;
    unsigned month, date;
    month_day(day, &month, &date);
    if (!(rule->months & (1u << month))) return 0;
    const int monthday = (rule->days >> date) & 1;
    return rule->days_or_weekdays ? monthday || week : monthday && week;
}

static int distance_valid(int64_t value, int64_t known)
{
    return value > known - DAY_MS && value < known + DAY_MS;
}

static int to_wall(const dl_schedule_zone *zone, int64_t utc, int64_t *wall)
{
    return zone->to_wall(zone->context, utc, wall) == DL_SCHEDULE_ZONE_OK &&
           distance_valid(*wall, utc);
}

/* Find a date's first or last eligible instant, without walking inactive
 * months' minutes or interpreting every minute on an entirely distant date. */
static dl_schedule_status match_time(const dl_schedule_calendar *rule, const dl_schedule_zone *zone,
    int64_t day, int64_t limit, int64_t wall_limit, int direction, int64_t *out)
{
    if (!dates_match(rule, day)) return DL_SCHEDULE_NOT_DUE;
    const int cron = rule->kind == DL_SCHEDULE_CRON;
    const int64_t midnight = day * DAY_MS;
    int slot = cron && direction < 0 ? 1439 : 0;
    for (; slot >= 0 && slot < (cron ? 1440 : 1); slot += direction) {
        if (cron && (!(rule->hours & (1u << (slot / 60))) ||
                     !(rule->minutes & (UINT64_C(1) << (slot % 60))))) continue;
        int64_t wall = midnight + (cron ? slot * MINUTE_MS : rule->time_ms);
        /* A local date past the offset horizon cannot contain an eligible tick. */
        if ((direction < 0 && wall >= limit + DAY_MS) ||
            (direction > 0 && wall <= limit - DAY_MS)) continue;
        if (direction > 0 && cron && wall < wall_limit) continue;
        int64_t utc = 0;
        dl_schedule_zone_status status = zone->from_wall(zone->context, wall, &utc);
        if (status == DL_SCHEDULE_ZONE_GAP) continue;
        if (status != DL_SCHEDULE_ZONE_OK || !distance_valid(utc, wall)) return DL_SCHEDULE_INVALID;
        if (instant(utc) && (direction > 0 ? utc > limit : utc <= limit)) {
            *out = utc;
            return DL_SCHEDULE_OK;
        }
    }
    return DL_SCHEDULE_NOT_DUE;
}

static dl_schedule_status forward(const dl_schedule_calendar *rule, const dl_schedule_zone *zone,
    int64_t now, int64_t after_day, int64_t *out)
{
    int64_t wall = 0;
    if (!to_wall(zone, now, &wall)) return DL_SCHEDULE_INVALID;
    int64_t day = day_of(wall);
    if (after_day >= day) day = after_day + 1;
    const int64_t ceiling = day_of(DL_SCHEDULE_MAX_MS) + 1;
    const int64_t horizon = day + GREGORIAN_CYCLE;
    for (; day <= ceiling && day <= horizon; ++day) {
        dl_schedule_status result = match_time(rule, zone, day, now, wall, 1, out);
        if (result != DL_SCHEDULE_NOT_DUE) return result;
    }
    return DL_SCHEDULE_OUT_OF_RANGE;
}

dl_schedule_status dl_schedule_calendar_first(const dl_schedule_calendar *rule,
    const dl_schedule_zone *zone, int64_t now, int64_t *out)
{
    if (!out || !instant(now) || !valid(rule, zone)) return DL_SCHEDULE_INVALID;
    return forward(rule, zone, now, INT64_MIN, out);
}

dl_schedule_status dl_schedule_calendar_due(const dl_schedule_calendar *rule,
    const dl_schedule_zone *zone, int64_t target, int64_t now, dl_schedule_occurrence *out)
{
    if (!out || !instant(target) || !instant(now) || !valid(rule, zone)) return DL_SCHEDULE_INVALID;
    if (now < target) return DL_SCHEDULE_NOT_DUE;
    dl_schedule_occurrence answer = {.occurrence_ms = target};
    int64_t day = day_of(now) + 1;
    const int64_t floor = day_of(target) - 1;
    const int64_t horizon = day - GREGORIAN_CYCLE;
    for (; day >= floor && day >= horizon; --day) {
        int64_t due = 0;
        dl_schedule_status result = match_time(rule, zone, day, now, 0, -1, &due);
        if (result == DL_SCHEDULE_INVALID) return result;
        if (result == DL_SCHEDULE_OK) {
            if (due > target) answer.occurrence_ms = due;
            break;
        }
    }
    int64_t after_day = INT64_MIN;
    if (rule->kind != DL_SCHEDULE_CRON) {
        int64_t wall = 0;
        if (!to_wall(zone, answer.occurrence_ms, &wall)) return DL_SCHEDULE_INVALID;
        after_day = day_of(wall);
    }
    dl_schedule_status result = forward(rule, zone, now, after_day, &answer.next_ms);
    if (result == DL_SCHEDULE_INVALID) return result;
    answer.has_next = result == DL_SCHEDULE_OK;
    *out = answer;
    return DL_SCHEDULE_OK;
}
