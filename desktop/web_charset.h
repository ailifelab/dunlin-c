#ifndef DUNLIN_DESKTOP_WEB_CHARSET_H
#define DUNLIN_DESKTOP_WEB_CHARSET_H

#include <stddef.h>

/* Decode borrowed web bytes into an owned UTF-8 string, bounded by limit.
 * An empty charset means UTF-8; a raw prefix may end mid-character.
 * Returns NULL for unsupported encodings, malformed input or allocation failure.
 * The caller frees the result and supplies a non-NULL truncated flag. */
char *dc_web_decode_text(char *bytes, size_t size, const char *charset, size_t limit, int *truncated);

#endif
