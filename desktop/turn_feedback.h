#ifndef DUNLIN_TURN_FEEDBACK_H
#define DUNLIN_TURN_FEEDBACK_H
#include "internal.h"
struct json_object *dc_turn_feedback_request(dc_store *,struct json_object *);
void dc_turn_feedback_note_interruption(dc_store *,const char *chat,const char *run,
    struct json_object *checkpoint,int status,const char *detail);
#endif
