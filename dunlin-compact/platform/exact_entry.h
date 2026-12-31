#ifndef DUNLIN_PLATFORM_EXACT_ENTRY_H
#define DUNLIN_PLATFORM_EXACT_ENTRY_H

#ifdef __APPLE__
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <sys/attr.h>
#include <unistd.h>
#endif

/* A case or normalization alias may resolve to a different directory entry
 * on macOS. Require the caller's exact leaf spelling before using that name.
 * This complements the caller's descriptor, ownership and no-follow checks. */
static inline int exact_entry(int root, const char *name, int allow_missing) {
#ifdef __APPLE__
    struct attrlist attributes = {.bitmapcount = ATTR_BIT_MAP_COUNT, .commonattr = ATTR_CMN_NAME};
    struct {
        uint32_t length;
        attrreference_t name;
        char storage[NAME_MAX + 4];
    } data;
    if (getattrlistat(root, name, &attributes, &data, sizeof data, FSOPT_NOFOLLOW))
        return allow_missing && errno == ENOENT ? 0 : -1;
    if (data.name.attr_dataoffset < (int32_t)sizeof data.name ||
        (size_t)data.name.attr_dataoffset > sizeof data - sizeof data.length ||
        data.length > sizeof data)
        goto invalid;
    size_t offset = sizeof data.length + (size_t)data.name.attr_dataoffset;
    size_t length = strlen(name) + 1;
    if (offset > data.length || data.name.attr_length > data.length - offset)
        goto invalid;
    if (data.name.attr_length != length || memcmp((char *)&data + offset, name, length)) {
        errno = ESTALE;
        return -1;
    }
    return 0;
invalid:
    errno = EIO;
    return -1;
#else
    (void)root;
    (void)name;
    (void)allow_missing;
    return 0;
#endif
}

#endif
