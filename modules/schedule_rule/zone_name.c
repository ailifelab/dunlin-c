#include "dunlin/schedule_zone_name.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *key;
    const char *canonical;
} zone_name;

static const zone_name names[] = {
#include "zone_names.inc"
};

static int compare_name(const void *key, const void *row)
{
    return strcmp(key, ((const zone_name *)row)->key);
}

const char *dl_schedule_zone_canonical(const char *name)
{
    if (!name || !*name) return NULL;
    if (!strcmp(name, "UTC")) return "UTC";
    if (!strchr(name, '/')) return NULL;
    char key[256];
    size_t length = strlen(name);
    if (length >= sizeof key) return NULL;
    for (size_t i = 0; i <= length; ++i) {
        char c = name[i];
        key[i] = c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
    }
    const zone_name *match = bsearch(key, names, sizeof names / sizeof names[0],
                                    sizeof names[0], compare_name);
    return match ? match->canonical : NULL;
}
