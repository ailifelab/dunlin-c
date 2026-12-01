#ifndef DUNLIN_WEB_SEARCH_QUERY_H
#define DUNLIN_WEB_SEARCH_QUERY_H

#include "dunlin/compact/agent.h"
#include "dunlin/web_search_exa.h"
#include <string.h>

static inline int dl_web_nonblank(const char *text)
{
    /* The same whitespace set as String.trim() for queries and highlights. */
    static const char *const unicode[] = {
        "\xc2\xa0", "\xe1\x9a\x80", "\xe2\x80\xa8", "\xe2\x80\xa9",
        "\xe2\x80\xaf", "\xe2\x81\x9f", "\xe3\x80\x80", "\xef\xbb\xbf"
    };
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        if (*p == ' ' || (*p >= 9 && *p <= 13)) {
            p++;
            continue;
        }
        if (p[0] == 0xe2 && p[1] == 0x80 && p[2] >= 0x80 && p[2] <= 0x8a) {
            p += 3;
            continue;
        }
        size_t i = 0;
        for (; i < sizeof unicode / sizeof unicode[0]; i++) {
            size_t n = strlen(unicode[i]);
            if (!strncmp((const char *)p, unicode[i], n)) {
                p += n;
                break;
            }
        }
        if (i == sizeof unicode / sizeof unicode[0])
            return 1;
    }
    return 0;
}

static inline int dl_web_query_valid(const char *text, size_t size)
{
    return text && size <= DL_EXA_QUERY_LIMIT && ah_utf8_text(text, size) &&
        dl_web_nonblank(text);
}

#endif
