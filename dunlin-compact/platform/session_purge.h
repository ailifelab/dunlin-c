#ifndef DUNLIN_SESSION_PURGE_INTERNAL_H
#define DUNLIN_SESSION_PURGE_INTERNAL_H

#include "dunlin/compact/runtime.h"

dunlin_session_purge_status dunlin_posix_preview_purge(const ah_session_service *,const char *,
                                                       dunlin_session_purge_preview *);
dunlin_session_purge_status dunlin_posix_apply_purge(const ah_session_service *,const char *,
    const char *,const char *,dunlin_session_purge_preview *);

#endif
