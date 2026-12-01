#ifndef DUNLIN_PERSON_SESSION_INTERNAL_H
#define DUNLIN_PERSON_SESSION_INTERNAL_H

#include <string.h>
#include "profile_hash.h"

#define DUNLIN_SESSION_OWNER "_dunlin_person_owner"
#define DUNLIN_SESSION_PUBLIC "_dunlin_conversation"
#define DUNLIN_SESSION_PROFILE "_dunlin_profile"

static inline int dunlin_session_token(const char *value)
{
    return value && *value && strlen(value) <= 64 &&
        value[strspn(value, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")] == 0;
}

static inline void dunlin_person_session_id(const char *owner, const char *conversation,
                                           const char *profile, char out[65])
{
    dunlin_profile_session_id(conversation, "dunlin-person-session-v1", owner, profile, "", out);
}

#endif
