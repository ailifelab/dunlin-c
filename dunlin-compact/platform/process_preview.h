#ifndef DUNLIN_PROCESS_PREVIEW_H
#define DUNLIN_PROCESS_PREVIEW_H
#include <dunlin/compact/tools.h>

/* Internal POSIX observer. Synchronous, borrowed until return. Output bytes
 * are provisional. An idle tick carries NULL, 0. Neither replaces a receipt. */
typedef void (*ah_process_preview)(void *, const char *, const char *, size_t);
#ifndef __APPLE__
__attribute__((visibility("hidden")))
ah_status ah_posix_preview_call(const ah_tool_service *, const char *, struct json_object *,
    const ah_hooks *, size_t, unsigned, char **, ah_process_preview, void *);
#endif
#endif
